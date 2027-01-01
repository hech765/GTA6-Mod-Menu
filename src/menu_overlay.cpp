#include "menu_overlay.hpp"

#include <objidl.h>
#include <gdiplus.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

namespace mm {
namespace {

using namespace Gdiplus;

void enable_thread_hidpi() {
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (!u32) return;
    using SetDpiCtxFn = HANDLE(WINAPI*)(HANDLE);
    auto set_ctx = reinterpret_cast<SetDpiCtxFn>(GetProcAddress(u32, "SetThreadDpiAwarenessContext"));
    if (!set_ctx) return;
    if (!set_ctx(reinterpret_cast<HANDLE>(static_cast<intptr_t>(-4)))) {
        set_ctx(reinterpret_cast<HANDLE>(static_cast<intptr_t>(-3)));
    }
}

bool is_valid_game_window(HWND hwnd, DWORD my_pid) {
    if (!hwnd || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != my_pid) return false;
    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (ex & WS_EX_TOOLWINDOW) return false;
    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) return false;
    return (rc.right - rc.left) >= 320 && (rc.bottom - rc.top) >= 200;
}

struct FindWinCtx {
    DWORD pid = 0;
    HWND best = nullptr;
    int64_t best_area = 0;
};

BOOL CALLBACK enum_game_win_proc(HWND hwnd, LPARAM lparam) {
    auto* ctx = reinterpret_cast<FindWinCtx*>(lparam);
    if (!is_valid_game_window(hwnd, ctx->pid)) return TRUE;
    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) return TRUE;
    int64_t area = static_cast<int64_t>(rc.right - rc.left) * static_cast<int64_t>(rc.bottom - rc.top);
    if (area > ctx->best_area) {
        ctx->best_area = area;
        ctx->best = hwnd;
    }
    return TRUE;
}

HWND resolve_game_window(HWND& cached, DWORD my_pid) {
    HWND fg = GetForegroundWindow();
    if (is_valid_game_window(fg, my_pid)) {
        cached = fg;
        return fg;
    }
    if (cached && IsWindow(cached) && is_valid_game_window(cached, my_pid)) {
        return cached;
    }
    FindWinCtx ctx{};
    ctx.pid = my_pid;
    EnumWindows(enum_game_win_proc, reinterpret_cast<LPARAM>(&ctx));
    cached = ctx.best;
    return cached;
}

LRESULT CALLBACK overlay_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void add_round_rect(GraphicsPath& path, float x, float y, float w, float h, float r) {
    r = std::min(r, std::min(w, h) * 0.5f);
    if (r <= 0.5f) {
        path.AddRectangle(RectF(x, y, w, h));
        return;
    }
    float d = r * 2.0f;
    path.AddArc(x, y, d, d, 180.0f, 90.0f);
    path.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
    path.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    path.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

void fill_round(Graphics& g, const Brush& br, float x, float y, float w, float h, float r) {
    GraphicsPath p;
    add_round_rect(p, x, y, w, h, r);
    g.FillPath(&br, &p);
}

void stroke_round(Graphics& g, const Pen& pen, float x, float y, float w, float h, float r) {
    GraphicsPath p;
    add_round_rect(p, x, y, w, h, r);
    g.DrawPath(&pen, &p);
}

void draw_search_icon(Graphics& g, float x, float y, float sz, Color col) {
    Pen pen(col, std::max(1.4f, sz * 0.13f));
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    float r = sz * 0.34f;
    g.DrawEllipse(&pen, x + sz * 0.10f, y + sz * 0.10f, r * 2.0f, r * 2.0f);
    g.DrawLine(&pen, x + sz * 0.64f, y + sz * 0.64f, x + sz * 0.90f, y + sz * 0.90f);
}

void draw_pill_chip(Graphics& g, const Font& font, const StringFormat& sf_center,
                    const std::wstring& text, float right_x, float cy, float h, float sc,
                    Color bg_col, Color border_col, Color fg_col) {
    RectF measured{};
    g.MeasureString(text.c_str(), -1, &font, PointF(0, 0), &measured);
    float pad_x = 9.0f * sc;
    float chip_w = std::max(36.0f * sc, measured.Width + pad_x * 2.0f);
    float x = right_x - chip_w;
    float y = cy - h * 0.5f;
    SolidBrush bg(bg_col);
    fill_round(g, bg, x, y, chip_w, h, h * 0.5f);
    Pen pen(border_col, std::max(1.0f, 1.0f * sc));
    stroke_round(g, pen, x, y, chip_w, h, h * 0.5f);
    SolidBrush fg(fg_col);
    g.DrawString(text.c_str(), -1, &font, RectF(x, y, chip_w, h), &sf_center, &fg);
}

// Cached GDI+ fonts & formats per DPI scale: zero per-keypress font allocation!
struct UiFonts {
    float scale = -1.0f;
    std::unique_ptr<FontFamily> ff;
    std::unique_ptr<Font> title;
    std::unique_ptr<Font> sub;
    std::unique_ptr<Font> tab;
    std::unique_ptr<Font> micro;
    std::unique_ptr<Font> stat_val;
    std::unique_ptr<Font> row;
    std::unique_ptr<Font> row_sel;
    std::unique_ptr<Font> chip;
    std::unique_ptr<Font> hint;
    StringFormat sf_left;
    StringFormat sf_right;
    StringFormat sf_center;

    UiFonts() {
        sf_left.SetAlignment(StringAlignmentNear);
        sf_left.SetLineAlignment(StringAlignmentCenter);
        sf_left.SetTrimming(StringTrimmingEllipsisCharacter);
        sf_left.SetFormatFlags(StringFormatFlagsNoWrap);

        sf_right.SetAlignment(StringAlignmentFar);
        sf_right.SetLineAlignment(StringAlignmentCenter);
        sf_right.SetTrimming(StringTrimmingEllipsisCharacter);
        sf_right.SetFormatFlags(StringFormatFlagsNoWrap);

        sf_center.SetAlignment(StringAlignmentCenter);
        sf_center.SetLineAlignment(StringAlignmentCenter);
        sf_center.SetFormatFlags(StringFormatFlagsNoWrap);
    }

    void release() {
        title.reset(); sub.reset(); tab.reset(); micro.reset();
        stat_val.reset(); row.reset(); row_sel.reset(); chip.reset(); hint.reset();
        ff.reset();
        scale = -1.0f;
    }

    void ensure(float sc) {
        if (std::fabs(sc - scale) < 0.005f && ff) return;
        scale = sc;
        ff = std::make_unique<FontFamily>(L"Segoe UI");
        title    = std::make_unique<Font>(ff.get(), 16.5f * sc, FontStyleBold, UnitPixel);
        sub      = std::make_unique<Font>(ff.get(), 11.2f * sc, FontStyleRegular, UnitPixel);
        tab      = std::make_unique<Font>(ff.get(), 9.6f * sc,  FontStyleBold, UnitPixel);
        micro    = std::make_unique<Font>(ff.get(), 9.8f * sc,  FontStyleBold, UnitPixel);
        stat_val = std::make_unique<Font>(ff.get(), 14.5f * sc, FontStyleBold, UnitPixel);
        row      = std::make_unique<Font>(ff.get(), 13.2f * sc, FontStyleRegular, UnitPixel);
        row_sel  = std::make_unique<Font>(ff.get(), 13.2f * sc, FontStyleBold, UnitPixel);
        chip     = std::make_unique<Font>(ff.get(), 10.4f * sc, FontStyleBold, UnitPixel);
        hint     = std::make_unique<Font>(ff.get(), 11.0f * sc, FontStyleRegular, UnitPixel);
    }
};

struct DibSurface {
    HDC mem_dc = nullptr;
    HBITMAP dib = nullptr;
    HGDIOBJ old_bmp = nullptr;
    void* bits = nullptr;
    int w = 0;
    int h = 0;

    ~DibSurface() { release(); }

    void release() {
        if (mem_dc && old_bmp) SelectObject(mem_dc, old_bmp);
        if (dib) DeleteObject(dib);
        if (mem_dc) DeleteDC(mem_dc);
        mem_dc = nullptr; dib = nullptr; old_bmp = nullptr; bits = nullptr; w = h = 0;
    }

    bool ensure(int nw, int nh) {
        if (nw <= 0 || nh <= 0) return false;
        if (mem_dc && dib && w == nw && h == nh) return true;
        release();
        HDC screen = GetDC(nullptr);
        mem_dc = CreateCompatibleDC(screen);
        ReleaseDC(nullptr, screen);
        if (!mem_dc) return false;

        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = nw;
        bi.bmiHeader.biHeight = -nh;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        dib = CreateDIBSection(mem_dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dib) { release(); return false; }
        old_bmp = SelectObject(mem_dc, dib);
        w = nw; h = nh;
        return true;
    }
};

void render_menu(HWND hwnd, DibSurface& surf, UiFonts& F, const MenuState& s, const RECT& game_rc, float alpha_f) {
    int gh = std::max(400, static_cast<int>(game_rc.bottom - game_rc.top));
    float sc = std::clamp(static_cast<float>(gh) / 1080.0f, 0.78f, 1.80f);
    F.ensure(sc);

    const float pad = 16.0f * sc;
    const float header_h = 26.0f * sc;
    const float main_tabs_h = 34.0f * sc;
    const float status_h = 30.0f * sc;
    const float footer_h = 22.0f * sc;

    float body_h = 0.0f;
    const float row_h = 32.0f * sc;
    if (s.tab == MainTab::Vehicles) {
        const float search_h = 38.0f * sc;
        const float cat_h = 30.0f * sc;
        body_h = search_h + 8.0f * sc + cat_h + 10.0f * sc + kVisibleVehRows * row_h;
    } else if (s.tab == MainTab::CarMods) {
        const float info_h = 52.0f * sc;
        const float opt_row_h = 33.0f * sc;
        int vis = std::min<int>(kVisibleCarRows, std::max<int>(1, static_cast<int>(s.car_mods_rows.size())));
        body_h = info_h + 10.0f * sc + static_cast<float>(vis) * opt_row_h;
    } else if (s.tab == MainTab::Weapons) {
        const float act_h = 31.0f * sc;
        const float search_h = 36.0f * sc;
        const float cat_h = 29.0f * sc;
        const float wrow_h = 30.0f * sc;
        int nact = static_cast<int>(s.weapon_action_rows.size());
        body_h = static_cast<float>(nact) * act_h + 8.0f * sc + search_h + 7.0f * sc +
                 cat_h + 8.0f * sc + kVisibleWeapRows * wrow_h;
    } else if (s.tab == MainTab::Player) {
        const float info_h = 96.0f * sc;
        const float opt_row_h = 33.0f * sc;
        int vis = std::min<int>(kVisiblePlayerRows, std::max<int>(1, static_cast<int>(s.player_rows.size())));
        body_h = info_h + 10.0f * sc + static_cast<float>(vis) * opt_row_h;
    } else if (s.tab == MainTab::World) {
        const float info_h = 54.0f * sc;
        const float opt_row_h = 33.0f * sc;
        int vis = std::min<int>(kVisibleWorldRows, std::max<int>(1, static_cast<int>(s.world_rows.size())));
        body_h = info_h + 10.0f * sc + static_cast<float>(vis) * opt_row_h;
    } else if (s.tab == MainTab::Active) {
        const float info_h = 52.0f * sc;
        const float opt_row_h = 33.0f * sc;
        body_h = info_h + 10.0f * sc + static_cast<float>(kVisibleActiveRows) * opt_row_h;
    } else {
        const float bal_h = 92.0f * sc;
        const float sub_tabs_h = 30.0f * sc;
        const float inp_h = (s.money_input_mode != MoneyInputMode::None) ? (48.0f * sc + 8.0f * sc) : 0.0f;
        body_h = bal_h + 10.0f * sc + sub_tabs_h + 10.0f * sc +
                 static_cast<float>(s.money_rows.size()) * (30.0f * sc) + inp_h;
    }

    const int card_w = static_cast<int>(std::lround(548.0f * sc));
    const int card_h = static_cast<int>(std::lround(
        pad + header_h + 10.0f * sc + main_tabs_h + 12.0f * sc + body_h +
        10.0f * sc + status_h + 8.0f * sc + footer_h + pad * 0.85f));

    if (!surf.ensure(card_w, card_h)) return;
    std::memset(surf.bits, 0, static_cast<size_t>(card_w) * static_cast<size_t>(card_h) * 4);

    Graphics g(surf.mem_dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);

    const float W = static_cast<float>(card_w);
    const float H = static_cast<float>(card_h);
    const float content_w = W - pad * 2.0f;

    // ---- Main Obsidian Dark-Glass Surface ----
    LinearGradientBrush bg_br(
        PointF(0, 0), PointF(0, H),
        Color(242, 14, 16, 24), Color(246, 9, 11, 17));
    fill_round(g, bg_br, 1.0f, 1.0f, W - 2.0f, H - 2.0f, 14.0f * sc);

    // Subtle warm Vice City top ambient glow strip
    LinearGradientBrush accent_br(
        PointF(pad, 0), PointF(W - pad, 0),
        Color(255, 255, 76, 152), Color(255, 255, 190, 88));
    fill_round(g, accent_br, 14.0f * sc, 1.0f, W - 28.0f * sc, 3.0f * sc, 1.5f * sc);

    // Crisp outer glass border + subtle inner hairline
    Pen outer_pen(Color(90, 255, 255, 255), std::max(1.0f, 1.1f * sc));
    stroke_round(g, outer_pen, 1.0f, 1.0f, W - 2.0f, H - 2.0f, 14.0f * sc);
    Pen inner_pen(Color(24, 255, 255, 255), 1.0f);
    stroke_round(g, inner_pen, 2.5f, 2.5f, W - 5.0f, H - 5.0f, 12.5f * sc);

    // Palette brushes
    SolidBrush white_br(Color(252, 246, 248, 255));
    SolidBrush soft_br(Color(225, 212, 218, 234));
    SolidBrush muted_br(Color(168, 154, 164, 188));
    SolidBrush green_br(Color(255, 92, 236, 162));
    SolidBrush gold_br(Color(255, 255, 206, 102));
    SolidBrush pink_br(Color(255, 255, 108, 174));
    SolidBrush cyan_br(Color(255, 98, 218, 255));

    float y = pad;

    // ---- HEADER ----
    g.DrawString(L"GTA VI", -1, F.title.get(), RectF(pad, y, 76.0f * sc, header_h), &F.sf_left, &white_br);
    g.DrawString(L"MOD MENU", -1, F.tab.get(), RectF(pad + 66.0f * sc, y + 1.0f * sc, 100.0f * sc, header_h), &F.sf_left, &pink_br);
    if (s.busy) {
        g.DrawString(L"Applying...", -1, F.sub.get(), RectF(pad + 150.0f * sc, y + 1.0f * sc, 110.0f * sc, header_h),
                     &F.sf_left, &gold_br);
    }

    // Right keycap chip: [F4] Close
    draw_pill_chip(g, *F.chip, F.sf_center, utf8_to_wide(s.toggle_key + " Close"),
                   W - pad, y + header_h * 0.5f, 22.0f * sc, sc,
                   Color(175, 28, 34, 48), Color(95, 98, 218, 255), Color(255, 140, 228, 255));
    y += header_h + 10.0f * sc;

    // ---- SEGMENTED TOP NAVIGATION BAR ----
    SolidBrush seg_bg(Color(215, 20, 23, 34));
    fill_round(g, seg_bg, pad, y, content_w, main_tabs_h, 10.0f * sc);
    Pen seg_pen(Color(42, 255, 255, 255), 1.0f);
    stroke_round(g, seg_pen, pad, y, content_w, main_tabs_h, 10.0f * sc);

    float mtab_inset = 3.0f * sc;
    float mtab_gap = 2.0f * sc;
    float mtab_w = (content_w - mtab_inset * 2.0f - mtab_gap * 6.0f) / 7.0f;
    float mtab_h = main_tabs_h - mtab_inset * 2.0f;
    const wchar_t* mtab_names[7] = { L"VEHICLES", L"CAR MODS", L"WEAPONS", L"PLAYER", L"WORLD", L"MONEY", L"ACTIVE" };
    for (int i = 0; i < 7; ++i) {
        float tx = pad + mtab_inset + i * (mtab_w + mtab_gap);
        float ty = y + mtab_inset;
        bool active = (static_cast<int>(s.tab) == i);
        if (active) {
            LinearGradientBrush act_br(
                PointF(tx, ty), PointF(tx + mtab_w, ty + mtab_h),
                Color(255, 232, 62, 138), Color(255, 198, 52, 128));
            fill_round(g, act_br, tx, ty, mtab_w, mtab_h, 7.5f * sc);
            Pen act_pen(Color(115, 255, 195, 222), 1.0f);
            stroke_round(g, act_pen, tx, ty, mtab_w, mtab_h, 7.5f * sc);
        }
        g.DrawString(mtab_names[i], -1, F.tab.get(), RectF(tx, ty, mtab_w, mtab_h),
                     &F.sf_center, active ? &white_br : &muted_br);
    }
    y += main_tabs_h + 12.0f * sc;

    // Shared row renderer helper
    auto draw_row_shell = [&](float rx, float ry, float rw, float rh, bool sel, Color bar_col) {
        if (sel) {
            LinearGradientBrush sel_br(
                PointF(rx, ry), PointF(rx + rw, ry),
                Color(230, 44, 50, 74), Color(205, 30, 34, 52));
            fill_round(g, sel_br, rx, ry, rw, rh, 8.0f * sc);
            Pen sel_pen(Color(85, bar_col.GetR(), bar_col.GetG(), bar_col.GetB()), 1.0f);
            stroke_round(g, sel_pen, rx, ry, rw, rh, 8.0f * sc);
            SolidBrush bar(bar_col);
            fill_round(g, bar, rx + 2.0f * sc, ry + 5.0f * sc, 3.2f * sc, rh - 10.0f * sc, 1.6f * sc);
        } else {
            SolidBrush idle_br(Color(115, 20, 23, 34));
            fill_round(g, idle_br, rx, ry, rw, rh, 8.0f * sc);
        }
    };

    if (s.tab == MainTab::Vehicles) {
        // ---- SEARCH BAR ----
        const float search_h = 38.0f * sc;
        bool on_search = (s.vehicle_cursor == -2) || s.searching_vehicles;
        SolidBrush sbg(s.searching_vehicles ? Color(240, 22, 27, 42)
                                            : (on_search ? Color(225, 36, 42, 62) : Color(195, 19, 22, 33)));
        fill_round(g, sbg, pad, y, content_w, search_h, 9.0f * sc);
        Pen spen(s.searching_vehicles ? Color(255, 255, 206, 102)
                                      : (on_search ? Color(220, 255, 108, 174) : Color(55, 255, 255, 255)),
                 std::max(1.1f, 1.3f * sc));
        stroke_round(g, spen, pad, y, content_w, search_h, 9.0f * sc);

        float icon_sz = 15.0f * sc;
        draw_search_icon(g, pad + 12.0f * sc, y + (search_h - icon_sz) * 0.5f, icon_sz,
                         s.searching_vehicles ? Color(255, 255, 206, 102) : Color(210, 192, 202, 224));

        std::string stext;
        if (s.searching_vehicles) {
            stext = s.vehicle_query.empty() ? "Type vehicle name or category... _" : (s.vehicle_query + "_");
        } else if (!s.vehicle_query.empty()) {
            stext = s.vehicle_query;
        } else {
            stext = "Search vehicles... (Enter or /)";
        }
        std::wstring wst = utf8_to_wide(stext);
        g.DrawString(wst.c_str(), -1, s.searching_vehicles ? F.row_sel.get() : F.row.get(),
                     RectF(pad + 34.0f * sc, y, content_w - 112.0f * sc, search_h),
                     &F.sf_left, (s.searching_vehicles || !s.vehicle_query.empty()) ? &white_br : &muted_br);

        draw_pill_chip(g, *F.chip, F.sf_center,
                       utf8_to_wide(std::to_string(s.filtered_vehicles) + "/" + std::to_string(s.total_vehicles)),
                       pad + content_w - 8.0f * sc, y + search_h * 0.5f, 20.0f * sc, sc,
                       Color(160, 28, 34, 50), Color(65, 255, 255, 255),
                       s.searching_vehicles ? Color(255, 255, 206, 102) : Color(255, 140, 224, 255));
        y += search_h + 8.0f * sc;

        // ---- CATEGORY BAR ----
        const float cat_h = 30.0f * sc;
        bool on_cat = (!s.searching_vehicles && s.vehicle_cursor == -1);
        draw_row_shell(pad, y, content_w, cat_h, on_cat, Color(255, 255, 108, 174));
        g.DrawString(L"CATEGORY", -1, F.micro.get(), RectF(pad + 13.0f * sc, y, 90.0f * sc, cat_h), &F.sf_left, &muted_br);
        std::wstring wcat = utf8_to_wide("<  " + s.category_label + "  >");
        g.DrawString(wcat.c_str(), -1, on_cat ? F.row_sel.get() : F.row.get(),
                     RectF(pad + 90.0f * sc, y, content_w - 104.0f * sc, cat_h),
                     &F.sf_right, on_cat ? &gold_br : &soft_br);
        y += cat_h + 10.0f * sc;

        // ---- SCROLLABLE VEHICLE ROWS ----
        const float list_x = pad;
        const float list_w = content_w - 9.0f * sc;
        const float list_top = y;

        if (s.visible_vehicles.empty()) {
            g.DrawString(L"No matching vehicles — clear search or type a raw model name", -1, F.sub.get(),
                         RectF(list_x, list_top, list_w, kVisibleVehRows * row_h), &F.sf_center, &muted_br);
        } else {
            for (int i = 0; i < static_cast<int>(s.visible_vehicles.size()); ++i) {
                int abs_idx = s.vehicle_scroll + i;
                bool sel = (s.vehicle_cursor == abs_idx);
                if (sel) {
                    draw_row_shell(list_x, y, list_w, row_h - 3.0f * sc, true,
                                   s.searching_vehicles ? Color(255, 255, 206, 102) : Color(255, 255, 108, 174));
                }
                const auto& r = s.visible_vehicles[i];
                std::wstring wlbl = utf8_to_wide(r.label);
                std::wstring wbadge = utf8_to_wide(r.badge);
                g.DrawString(wlbl.c_str(), -1, sel ? F.row_sel.get() : F.row.get(),
                             RectF(list_x + 13.0f * sc, y, list_w * 0.64f, row_h - 3.0f * sc),
                             &F.sf_left, sel ? &white_br : &soft_br);
                g.DrawString(wbadge.c_str(), -1, F.hint.get(),
                             RectF(list_x + list_w * 0.62f, y, list_w * 0.38f - 10.0f * sc, row_h - 3.0f * sc),
                             &F.sf_right, sel ? &gold_br : &muted_br);
                y += row_h;
            }
        }

        // Sleek scrollbar
        float track_x = W - pad - 4.0f * sc;
        float track_h = kVisibleVehRows * row_h - 4.0f * sc;
        SolidBrush tr_br(Color(45, 255, 255, 255));
        fill_round(g, tr_br, track_x, list_top, 3.5f * sc, track_h, 2.0f * sc);
        if (s.filtered_vehicles > kVisibleVehRows) {
            float frac = static_cast<float>(kVisibleVehRows) / static_cast<float>(s.filtered_vehicles);
            float thumb_h = std::max(20.0f * sc, track_h * frac);
            float max_scroll = static_cast<float>(s.filtered_vehicles - kVisibleVehRows);
            float pos_frac = std::clamp(static_cast<float>(s.vehicle_scroll) / max_scroll, 0.0f, 1.0f);
            float thumb_y = list_top + (track_h - thumb_h) * pos_frac;
            SolidBrush th_br(Color(220, 255, 108, 174));
            fill_round(g, th_br, track_x, thumb_y, 3.5f * sc, thumb_h, 2.0f * sc);
        }
        y = list_top + kVisibleVehRows * row_h;

    } else if (s.tab == MainTab::CarMods) {
        // ---- CAR MODS HEADER CARD ----
        const float info_h = 52.0f * sc;
        SolidBrush pbg(Color(195, 20, 24, 36));
        fill_round(g, pbg, pad, y, content_w, info_h, 10.0f * sc);
        Pen ppen(Color(65, 98, 218, 255), 1.0f);
        stroke_round(g, ppen, pad, y, content_w, info_h, 10.0f * sc);

        g.DrawString(L"ACTIVE / NEAREST VEHICLE", -1, F.micro.get(),
                     RectF(pad + 13.0f * sc, y + 8.0f * sc, content_w * 0.65f, 14.0f * sc), &F.sf_left, &cyan_br);
        if (!s.car_mods_rows.empty()) {
            std::wstring cnt_str = utf8_to_wide(std::to_string(s.car_mods_cursor + 1) + " / " +
                                                std::to_string(s.car_mods_rows.size()));
            g.DrawString(cnt_str.c_str(), -1, F.micro.get(),
                         RectF(pad + content_w * 0.65f, y + 8.0f * sc, content_w * 0.35f - 13.0f * sc, 14.0f * sc),
                         &F.sf_right, &muted_br);
        }
        g.DrawString(L"Upgrades, durability, physics & stats for your current vehicle", -1, F.sub.get(),
                     RectF(pad + 13.0f * sc, y + 24.0f * sc, content_w - 26.0f * sc, 20.0f * sc), &F.sf_left, &soft_br);
        y += info_h + 10.0f * sc;

        const float opt_row_h = 33.0f * sc;
        const int total_rows = static_cast<int>(s.car_mods_rows.size());
        const int vis_rows = std::min<int>(kVisibleCarRows, std::max<int>(1, total_rows));
        const int max_scroll = std::max(0, total_rows - vis_rows);
        const int scroll = std::clamp(s.car_mods_scroll, 0, max_scroll);
        const bool show_scroll = total_rows > vis_rows;
        const float list_w = show_scroll ? (content_w - 9.0f * sc) : content_w;
        const float list_top = y;

        for (int vi = 0; vi < vis_rows && (scroll + vi) < total_rows; ++vi) {
            int i = scroll + vi;
            bool sel = (i == s.car_mods_cursor);
            float rh = opt_row_h - 3.0f * sc;
            draw_row_shell(pad, y, list_w, rh, sel, Color(255, 98, 218, 255));

            const auto& r = s.car_mods_rows[i];
            if (r.is_slider) {
                g.DrawString(utf8_to_wide(r.label).c_str(), -1, sel ? F.row_sel.get() : F.row.get(),
                             RectF(pad + 14.0f * sc, y + 0.5f * sc, list_w * 0.56f, rh - 8.5f * sc),
                             &F.sf_left, sel ? &white_br : &soft_br);
                Color bg = sel ? Color(175, 70, 52, 20) : Color(155, 20, 48, 66);
                Color bd = sel ? Color(165, 255, 206, 102) : Color(115, 98, 218, 255);
                Color fg = sel ? Color(255, 255, 220, 128) : Color(255, 146, 230, 255);
                draw_pill_chip(g, *F.chip, F.sf_center, utf8_to_wide(r.badge),
                               pad + list_w - 10.0f * sc, y + rh * 0.5f, 19.0f * sc, sc, bg, bd, fg);

                float px0 = pad + 14.0f * sc;
                float py0 = y + rh - 5.2f * sc;
                if (r.slider_steps > 0) {
                    float pip_w = std::min(12.0f * sc, (78.0f * sc - (r.slider_steps - 1) * 3.0f * sc) / static_cast<float>(r.slider_steps));
                    float pip_h = 2.8f * sc;
                    for (int k = 0; k < r.slider_steps; ++k) {
                        bool lit = (k <= r.slider_val);
                        Color lit_col = sel ? Color(255, 255, 206, 102) : Color(210, 98, 218, 255);
                        SolidBrush pbr(lit ? lit_col : Color(55, 255, 255, 255));
                        fill_round(g, pbr, px0 + k * (pip_w + 3.0f * sc), py0, pip_w, pip_h, 1.4f * sc);
                    }
                }
            } else {
                g.DrawString(utf8_to_wide(r.label).c_str(), -1, sel ? F.row_sel.get() : F.row.get(),
                             RectF(pad + 14.0f * sc, y, list_w * 0.66f, rh),
                             &F.sf_left, sel ? &white_br : &soft_br);

                if (!r.badge.empty()) {
                    Color bg(150, 38, 42, 58), bd(70, 255, 255, 255), fg(230, 200, 208, 224);
                    if (r.badge == "ON" || r.badge == "Clean" || r.badge == "Repair" || r.badge == "Upright") {
                        bg = Color(150, 18, 62, 44); bd = Color(120, 92, 236, 162); fg = Color(255, 118, 244, 178);
                    } else if (r.badge == "NOS 100%" || r.badge == "Perf Only") {
                        bg = Color(150, 18, 52, 74); bd = Color(120, 98, 218, 255); fg = Color(255, 134, 228, 255);
                    } else if (r.badge == "Shop Kit") {
                        bg = Color(150, 74, 24, 54); bd = Color(120, 255, 108, 174); fg = Color(255, 255, 146, 198);
                    } else if (r.badge == "MAXED") {
                        bg = Color(150, 72, 54, 18); bd = Color(135, 255, 206, 102); fg = Color(255, 255, 216, 128);
                    } else if (r.badge == "Stock") {
                        bg = Color(155, 76, 30, 38); bd = Color(135, 255, 136, 148); fg = Color(255, 255, 182, 190);
                    }
                    draw_pill_chip(g, *F.chip, F.sf_center, utf8_to_wide(r.badge),
                                   pad + list_w - 10.0f * sc, y + rh * 0.5f, 19.0f * sc, sc, bg, bd, fg);
                }
            }
            y += opt_row_h;
        }

        if (show_scroll) {
            float track_x = W - pad - 4.0f * sc;
            float track_h = static_cast<float>(vis_rows) * opt_row_h - 4.0f * sc;
            SolidBrush tr_br(Color(45, 255, 255, 255));
            fill_round(g, tr_br, track_x, list_top, 3.5f * sc, track_h, 2.0f * sc);
            float frac = static_cast<float>(vis_rows) / static_cast<float>(total_rows);
            float thumb_h = std::max(22.0f * sc, track_h * frac);
            float pos_frac = std::clamp(static_cast<float>(scroll) / static_cast<float>(max_scroll), 0.0f, 1.0f);
            float thumb_y = list_top + (track_h - thumb_h) * pos_frac;
            SolidBrush th_br(Color(225, 98, 218, 255));
            fill_round(g, th_br, track_x, thumb_y, 3.5f * sc, thumb_h, 2.0f * sc);
        }
        y = list_top + static_cast<float>(vis_rows) * opt_row_h;

    } else if (s.tab == MainTab::Weapons) {
        // ---- WEAPONS QUICK ACTIONS (-6 .. -3) ----
        const float act_h = 31.0f * sc;
        const int nact = static_cast<int>(s.weapon_action_rows.size());
        for (int i = 0; i < nact; ++i) {
            int cur_id = -6 + i;
            bool sel = (!s.searching_weapons && s.weapon_cursor == cur_id);
            float rh = act_h - 3.0f * sc;
            draw_row_shell(pad, y, content_w, rh, sel, Color(255, 255, 196, 88));
            const auto& r = s.weapon_action_rows[i];
            if (r.is_slider) {
                g.DrawString(utf8_to_wide(r.label).c_str(), -1, sel ? F.row_sel.get() : F.row.get(),
                             RectF(pad + 14.0f * sc, y + 0.5f * sc, content_w * 0.54f, rh - 8.0f * sc),
                             &F.sf_left, sel ? &white_br : &soft_br);
                draw_pill_chip(g, *F.chip, F.sf_center, utf8_to_wide(r.badge),
                               pad + content_w - 10.0f * sc, y + rh * 0.5f, 18.5f * sc, sc,
                               sel ? Color(175, 74, 54, 18) : Color(155, 36, 42, 60),
                               sel ? Color(165, 255, 206, 102) : Color(95, 255, 206, 102),
                               Color(255, 255, 222, 134));
                float px0 = pad + 14.0f * sc;
                float py0 = y + rh - 5.0f * sc;
                if (r.slider_steps > 0) {
                    float pip_w = std::min(14.0f * sc, (78.0f * sc - (r.slider_steps - 1) * 3.0f * sc) / static_cast<float>(r.slider_steps));
                    for (int k = 0; k < r.slider_steps; ++k) {
                        SolidBrush pbr((k <= r.slider_val) ? Color(255, 255, 206, 102) : Color(55, 255, 255, 255));
                        fill_round(g, pbr, px0 + k * (pip_w + 3.0f * sc), py0, pip_w, 2.6f * sc, 1.3f * sc);
                    }
                }
            } else {
                g.DrawString(utf8_to_wide(r.label).c_str(), -1, sel ? F.row_sel.get() : F.row.get(),
                             RectF(pad + 14.0f * sc, y, content_w * 0.66f, rh),
                             &F.sf_left, sel ? &white_br : &soft_br);
                if (!r.badge.empty()) {
                    Color bg(155, 18, 64, 44), bd(130, 92, 236, 162), fg(255, 120, 246, 182);
                    if (r.badge == "Trunk UI") {
                        bg = Color(155, 74, 24, 54); bd = Color(125, 255, 108, 174); fg = Color(255, 255, 152, 204);
                    } else if (r.badge == "Max Ammo") {
                        bg = Color(155, 18, 52, 74); bd = Color(125, 98, 218, 255); fg = Color(255, 134, 228, 255);
                    }
                    draw_pill_chip(g, *F.chip, F.sf_center, utf8_to_wide(r.badge),
                                   pad + content_w - 10.0f * sc, y + rh * 0.5f, 18.5f * sc, sc, bg, bd, fg);
                }
            }
            y += act_h;
        }
        y += 8.0f * sc;

        // ---- WEAPON SEARCH BAR (-2) ----
        const float search_h = 36.0f * sc;
        bool on_search = (s.weapon_cursor == -2) || s.searching_weapons;
        SolidBrush sbg(s.searching_weapons ? Color(240, 22, 27, 42)
                                           : (on_search ? Color(225, 36, 42, 62) : Color(195, 19, 22, 33)));
        fill_round(g, sbg, pad, y, content_w, search_h, 9.0f * sc);
        Pen spen(s.searching_weapons ? Color(255, 255, 206, 102)
                                     : (on_search ? Color(220, 255, 196, 88) : Color(55, 255, 255, 255)),
                 std::max(1.1f, 1.3f * sc));
        stroke_round(g, spen, pad, y, content_w, search_h, 9.0f * sc);

        float icon_sz = 14.5f * sc;
        draw_search_icon(g, pad + 12.0f * sc, y + (search_h - icon_sz) * 0.5f, icon_sz,
                         s.searching_weapons ? Color(255, 255, 206, 102) : Color(210, 192, 202, 224));

        std::string stext = s.searching_weapons
            ? (s.weapon_query.empty() ? "Type weapon name or category... _" : (s.weapon_query + "_"))
            : (!s.weapon_query.empty() ? s.weapon_query : "Search all 117 weapons... (Enter or /)");
        g.DrawString(utf8_to_wide(stext).c_str(), -1, s.searching_weapons ? F.row_sel.get() : F.row.get(),
                     RectF(pad + 34.0f * sc, y, content_w - 112.0f * sc, search_h),
                     &F.sf_left, (s.searching_weapons || !s.weapon_query.empty()) ? &white_br : &muted_br);

        draw_pill_chip(g, *F.chip, F.sf_center,
                       utf8_to_wide(std::to_string(s.filtered_weapons) + "/" + std::to_string(s.total_weapons)),
                       pad + content_w - 8.0f * sc, y + search_h * 0.5f, 19.5f * sc, sc,
                       Color(160, 28, 34, 50), Color(65, 255, 255, 255), Color(255, 255, 212, 118));
        y += search_h + 7.0f * sc;

        // ---- WEAPON CATEGORY BAR (-1) ----
        const float cat_h = 29.0f * sc;
        bool on_cat = (!s.searching_weapons && s.weapon_cursor == -1);
        draw_row_shell(pad, y, content_w, cat_h, on_cat, Color(255, 255, 196, 88));
        g.DrawString(L"CATEGORY", -1, F.micro.get(), RectF(pad + 13.0f * sc, y, 90.0f * sc, cat_h), &F.sf_left, &muted_br);
        g.DrawString(utf8_to_wide("<  " + s.weapon_category_label + "  >").c_str(), -1,
                     on_cat ? F.row_sel.get() : F.row.get(),
                     RectF(pad + 90.0f * sc, y, content_w - 104.0f * sc, cat_h),
                     &F.sf_right, on_cat ? &gold_br : &soft_br);
        y += cat_h + 8.0f * sc;

        // ---- SCROLLABLE WEAPON CATALOG ----
        const float wrow_h = 30.0f * sc;
        const float list_x = pad;
        const float list_w = content_w - 9.0f * sc;
        const float list_top = y;

        if (s.visible_weapons.empty()) {
            g.DrawString(L"No matching weapons — clear search or enter a 0x hash", -1, F.sub.get(),
                         RectF(list_x, list_top, list_w, kVisibleWeapRows * wrow_h), &F.sf_center, &muted_br);
        } else {
            for (int i = 0; i < static_cast<int>(s.visible_weapons.size()); ++i) {
                int abs_idx = s.weapon_scroll + i;
                bool sel = (s.weapon_cursor == abs_idx);
                if (sel) {
                    draw_row_shell(list_x, y, list_w, wrow_h - 3.0f * sc, true, Color(255, 255, 196, 88));
                }
                const auto& r = s.visible_weapons[i];
                g.DrawString(utf8_to_wide(r.label).c_str(), -1, sel ? F.row_sel.get() : F.row.get(),
                             RectF(list_x + 13.0f * sc, y, list_w * 0.64f, wrow_h - 3.0f * sc),
                             &F.sf_left, sel ? &white_br : &soft_br);
                g.DrawString(utf8_to_wide(r.badge).c_str(), -1, F.hint.get(),
                             RectF(list_x + list_w * 0.62f, y, list_w * 0.38f - 10.0f * sc, wrow_h - 3.0f * sc),
                             &F.sf_right, sel ? &gold_br : &muted_br);
                y += wrow_h;
            }
        }

        float track_x = W - pad - 4.0f * sc;
        float track_h = kVisibleWeapRows * wrow_h - 4.0f * sc;
        SolidBrush tr_br(Color(45, 255, 255, 255));
        fill_round(g, tr_br, track_x, list_top, 3.5f * sc, track_h, 2.0f * sc);
        if (s.filtered_weapons > kVisibleWeapRows) {
            float frac = static_cast<float>(kVisibleWeapRows) / static_cast<float>(s.filtered_weapons);
            float thumb_h = std::max(18.0f * sc, track_h * frac);
            float max_scroll = static_cast<float>(s.filtered_weapons - kVisibleWeapRows);
            float pos_frac = std::clamp(static_cast<float>(s.weapon_scroll) / max_scroll, 0.0f, 1.0f);
            float thumb_y = list_top + (track_h - thumb_h) * pos_frac;
            SolidBrush th_br(Color(225, 255, 196, 88));
            fill_round(g, th_br, track_x, thumb_y, 3.5f * sc, thumb_h, 2.0f * sc);
        }
        y = list_top + kVisibleWeapRows * wrow_h;

    } else if (s.tab == MainTab::Player) {
        // ---- PLAYER 2x2 MINI-DASHBOARD CARDS ----
        const float info_h = 96.0f * sc;
        const float tile_gap = 6.0f * sc;
        const float tile_w = (content_w - tile_gap) * 0.5f;
        const float tile_h = (info_h - tile_gap) * 0.5f;

        if (s.player_status.valid) {
            auto draw_tile = [&](int col, int row, const wchar_t* lbl, const std::string& val,
                                 Color accent, float bar_frac) {
                float tx = pad + col * (tile_w + tile_gap);
                float ty = y + row * (tile_h + tile_gap);
                SolidBrush tbg(Color(195, 20, 23, 35));
                fill_round(g, tbg, tx, ty, tile_w, tile_h, 8.0f * sc);
                Pen tpen(Color(44, 255, 255, 255), 1.0f);
                stroke_round(g, tpen, tx, ty, tile_w, tile_h, 8.0f * sc);

                g.DrawString(lbl, -1, F.micro.get(), RectF(tx + 10.0f * sc, ty + 5.0f * sc, tile_w - 20.0f * sc, 13.0f * sc),
                             &F.sf_left, &muted_br);
                SolidBrush vbr(accent);
                g.DrawString(utf8_to_wide(val).c_str(), -1, F.stat_val.get(),
                             RectF(tx + 10.0f * sc, ty + 18.0f * sc, tile_w - 20.0f * sc, 19.0f * sc),
                             &F.sf_left, &vbr);

                if (bar_frac >= 0.0f) {
                    float bx = tx + 10.0f * sc;
                    float by = ty + tile_h - 6.0f * sc;
                    float bw = tile_w - 20.0f * sc;
                    SolidBrush track(Color(45, 255, 255, 255));
                    fill_round(g, track, bx, by, bw, 3.0f * sc, 1.5f * sc);
                    float f = std::clamp(bar_frac, 0.0f, 1.0f);
                    if (f > 0.01f) {
                        SolidBrush fill(accent);
                        fill_round(g, fill, bx, by, std::max(4.0f * sc, bw * f), 3.0f * sc, 1.5f * sc);
                    }
                }
            };

            std::string hp_str = (s.player_status.max_health > 0)
                ? (std::to_string(s.player_status.health) + " / " + std::to_string(s.player_status.max_health))
                : "-";
            if (s.player_status.always_max_health) hp_str += "  GOD";
            float hp_frac = (s.player_status.max_health > 0)
                ? static_cast<float>(s.player_status.health) / static_cast<float>(s.player_status.max_health)
                : 0.0f;

            std::string foc_str = s.player_status.focus_enabled
                ? std::to_string(static_cast<int>(std::lround(s.player_status.focus)))
                : "Locked";
            if (s.player_status.infinite_focus_stamina) foc_str += "  INF";
            if (s.player_status.wanted_level > 0) foc_str += "  " + std::to_string(s.player_status.wanted_level) + "*";
            float foc_frac = s.player_status.focus_enabled
                ? std::clamp(s.player_status.focus / 13.0f, 0.0f, 1.0f)
                : 0.0f;

            std::string fit_str = (s.player_status.muscle >= 0 && s.player_status.weight >= 0)
                ? ("Msc " + std::to_string(s.player_status.muscle) + "  •  Wt " + std::to_string(s.player_status.weight))
                : "-";

            std::string out_str = s.player_status.character + "  •  " + std::to_string(s.player_status.saved_outfits) + " Saved";

            draw_tile(0, 0, L"HEALTH", hp_str,
                      s.player_status.always_max_health ? Color(255, 98, 218, 255) : Color(255, 92, 236, 162), hp_frac);
            draw_tile(1, 0, L"FOCUS", foc_str, Color(255, 255, 206, 102), foc_frac);
            draw_tile(0, 1, L"PHYSIQUE", fit_str, Color(255, 236, 240, 252), -1.0f);
            draw_tile(1, 1, L"CHARACTER", out_str, Color(255, 255, 126, 186), -1.0f);
        } else {
            SolidBrush pbg(Color(185, 20, 23, 35));
            fill_round(g, pbg, pad, y, content_w, info_h, 10.0f * sc);
            g.DrawString(L"Waiting for active player character...", -1, F.sub.get(),
                         RectF(pad, y, content_w, info_h), &F.sf_center, &muted_br);
        }
        y += info_h + 10.0f * sc;

        // ---- SCROLLABLE PLAYER ACTION ROWS ----
        const float opt_row_h = 33.0f * sc;
        const int total_rows = static_cast<int>(s.player_rows.size());
        const int vis_rows = std::min<int>(kVisiblePlayerRows, std::max<int>(1, total_rows));
        const int max_scroll = std::max(0, total_rows - vis_rows);
        const int scroll = std::clamp(s.player_scroll, 0, max_scroll);
        const bool show_scroll = total_rows > vis_rows;
        const float list_w = show_scroll ? (content_w - 9.0f * sc) : content_w;
        const float list_top = y;

        for (int vi = 0; vi < vis_rows && (scroll + vi) < total_rows; ++vi) {
            int i = scroll + vi;
            bool sel = (i == s.player_cursor);
            float rh = opt_row_h - 3.0f * sc;
            draw_row_shell(pad, y, list_w, rh, sel, Color(255, 255, 108, 174));

            const auto& r = s.player_rows[i];
            if (r.is_slider) {
                g.DrawString(utf8_to_wide(r.label).c_str(), -1, sel ? F.row_sel.get() : F.row.get(),
                             RectF(pad + 14.0f * sc, y + 0.5f * sc, list_w * 0.54f, rh - 8.5f * sc),
                             &F.sf_left, sel ? &white_br : &soft_br);

                float right_edge = pad + list_w - 10.0f * sc;
                Color bg = sel ? Color(175, 70, 52, 20) : Color(155, 20, 48, 66);
                Color bd = sel ? Color(165, 255, 206, 102) : Color(115, 98, 218, 255);
                Color fg = sel ? Color(255, 255, 220, 128) : Color(255, 146, 230, 255);
                if (r.slider_warm) {
                    bg = sel ? Color(180, 78, 24, 56) : Color(150, 56, 20, 46);
                    bd = sel ? Color(175, 255, 108, 174) : Color(115, 255, 108, 174);
                    fg = Color(255, 255, 162, 210);
                }
                draw_pill_chip(g, *F.chip, F.sf_center, utf8_to_wide(r.badge),
                               right_edge, y + rh * 0.5f, 19.0f * sc, sc, bg, bd, fg);

                float px0 = pad + 14.0f * sc;
                float py0 = y + rh - 5.2f * sc;
                if (r.slider_steps > 0) {
                    float pip_gap = 3.0f * sc;
                    float pip_w = std::min(11.0f * sc, (82.0f * sc - (r.slider_steps - 1) * pip_gap) / static_cast<float>(r.slider_steps));
                    float pip_h = 2.8f * sc;
                    for (int k = 0; k < r.slider_steps; ++k) {
                        bool lit = (k <= r.slider_val);
                        Color lit_col = r.slider_warm
                            ? Color(255, 255, 118, 148)
                            : (sel ? Color(255, 255, 206, 102) : Color(210, 98, 218, 255));
                        SolidBrush pbr(lit ? lit_col : Color(55, 255, 255, 255));
                        fill_round(g, pbr, px0 + k * (pip_w + pip_gap), py0, pip_w, pip_h, 1.4f * sc);
                    }
                } else {
                    float bar_w = 78.0f * sc;
                    float bar_h = 2.8f * sc;
                    SolidBrush tr(Color(55, 255, 255, 255));
                    fill_round(g, tr, px0, py0, bar_w, bar_h, 1.4f * sc);
                    float frac = std::clamp(r.slider_frac, 0.0f, 1.0f);
                    if (frac > 0.01f) {
                        SolidBrush fl(r.slider_warm ? Color(255, 255, 108, 174) : Color(255, 98, 218, 255));
                        fill_round(g, fl, px0, py0, std::max(4.0f * sc, bar_w * frac), bar_h, 1.4f * sc);
                    }
                }
            } else {
                g.DrawString(utf8_to_wide(r.label).c_str(), -1, sel ? F.row_sel.get() : F.row.get(),
                             RectF(pad + 14.0f * sc, y, list_w * 0.64f, rh),
                             &F.sf_left, sel ? &white_br : &soft_br);
                if (!r.badge.empty()) {
                    Color bg(140, 34, 38, 52), bd(60, 255, 255, 255), fg(185, 178, 188, 208);
                    if (r.badge == "ON" || r.badge == "HP + Vitals" || r.badge == "Ready" ||
                        r.badge == "Clean" || r.badge == "Clear" || r.badge == "Max Pack") {
                        bg = Color(155, 18, 64, 44); bd = Color(130, 92, 236, 162); fg = Color(255, 120, 246, 182);
                    } else if (r.badge == "Full Focus" || r.badge == "Max Armour") {
                        bg = Color(155, 74, 54, 18); bd = Color(130, 255, 206, 102); fg = Color(255, 255, 218, 130);
                    } else if (r.badge == "Teleport" || r.badge == "Switch" || r.badge == "Wardrobe") {
                        bg = Color(155, 18, 52, 74); bd = Color(125, 98, 218, 255); fg = Color(255, 134, 228, 255);
                    } else if (r.badge == "Random Look" || r.badge.find("Saved") != std::string::npos) {
                        bg = Color(155, 74, 24, 54); bd = Color(125, 255, 108, 174); fg = Color(255, 255, 152, 204);
                    }
                    draw_pill_chip(g, *F.chip, F.sf_center, utf8_to_wide(r.badge),
                                   pad + list_w - 10.0f * sc, y + rh * 0.5f, 19.0f * sc, sc, bg, bd, fg);
                }
            }
            y += opt_row_h;
        }

        if (show_scroll) {
            float track_x = W - pad - 4.0f * sc;
            float track_h = static_cast<float>(vis_rows) * opt_row_h - 4.0f * sc;
            SolidBrush tr_br(Color(45, 255, 255, 255));
            fill_round(g, tr_br, track_x, list_top, 3.5f * sc, track_h, 2.0f * sc);
            float frac = static_cast<float>(vis_rows) / static_cast<float>(total_rows);
            float thumb_h = std::max(20.0f * sc, track_h * frac);
            float pos_frac = std::clamp(static_cast<float>(scroll) / static_cast<float>(max_scroll), 0.0f, 1.0f);
            float thumb_y = list_top + (track_h - thumb_h) * pos_frac;
            SolidBrush th_br(Color(225, 255, 108, 174));
            fill_round(g, th_br, track_x, thumb_y, 3.5f * sc, thumb_h, 2.0f * sc);
        }
        y = list_top + static_cast<float>(vis_rows) * opt_row_h;

    } else if (s.tab == MainTab::World) {
        // ---- WORLD 1x2 LIVE WEATHER & CLOCK HEADER ----
        const float info_h = 54.0f * sc;
        const float tile_gap = 6.0f * sc;
        const float tile_w = (content_w - tile_gap) * 0.5f;

        auto draw_world_tile = [&](int col, const wchar_t* lbl, const std::string& val, Color accent) {
            float tx = pad + col * (tile_w + tile_gap);
            SolidBrush tbg(Color(195, 20, 23, 35));
            fill_round(g, tbg, tx, y, tile_w, info_h, 9.0f * sc);
            Pen tpen(Color(48, accent.GetR(), accent.GetG(), accent.GetB()), 1.0f);
            stroke_round(g, tpen, tx, y, tile_w, info_h, 9.0f * sc);
            g.DrawString(lbl, -1, F.micro.get(), RectF(tx + 11.0f * sc, y + 6.0f * sc, tile_w - 22.0f * sc, 14.0f * sc),
                         &F.sf_left, &muted_br);
            SolidBrush vbr(accent);
            g.DrawString(utf8_to_wide(val).c_str(), -1, F.stat_val.get(),
                         RectF(tx + 11.0f * sc, y + 22.0f * sc, tile_w - 22.0f * sc, 24.0f * sc),
                         &F.sf_left, &vbr);
        };

        std::string w_val = s.world_status.weather_forced
            ? std::string(weather::weather_type_label(s.world_status.weather_idx))
            : "Game Cycle";
        if (s.world_status.weather_frozen) w_val += " • FROZEN";
        char clk_buf[48];
        std::snprintf(clk_buf, sizeof(clk_buf), "%02d:%02d%s",
                      s.world_status.hour, s.world_status.minute,
                      s.world_status.time_frozen ? " • FROZEN" : " • LIVE");
        draw_world_tile(0, L"WEATHER", w_val, Color(255, 98, 218, 255));
        draw_world_tile(1, L"WORLD CLOCK", s.world_status.valid ? std::string(clk_buf) : "Waiting...", Color(255, 255, 206, 102));
        y += info_h + 10.0f * sc;

        const float opt_row_h = 33.0f * sc;
        const int total_rows = static_cast<int>(s.world_rows.size());
        const int vis_rows = std::min<int>(kVisibleWorldRows, std::max<int>(1, total_rows));
        const int max_scroll = std::max(0, total_rows - vis_rows);
        const int scroll = std::clamp(s.world_scroll, 0, max_scroll);
        const bool show_scroll = total_rows > vis_rows;
        const float list_w = show_scroll ? (content_w - 9.0f * sc) : content_w;
        const float list_top = y;

        for (int vi = 0; vi < vis_rows && (scroll + vi) < total_rows; ++vi) {
            int i = scroll + vi;
            bool sel = (i == s.world_cursor);
            float rh = opt_row_h - 3.0f * sc;
            draw_row_shell(pad, y, list_w, rh, sel, Color(255, 98, 218, 255));

            const auto& r = s.world_rows[i];
            if (r.is_slider) {
                g.DrawString(utf8_to_wide(r.label).c_str(), -1, sel ? F.row_sel.get() : F.row.get(),
                             RectF(pad + 14.0f * sc, y + 0.5f * sc, list_w * 0.52f, rh - 8.5f * sc),
                             &F.sf_left, sel ? &white_br : &soft_br);
                Color bg = sel ? Color(175, 70, 52, 20) : Color(155, 20, 48, 66);
                Color bd = sel ? Color(165, 255, 206, 102) : Color(115, 98, 218, 255);
                Color fg = sel ? Color(255, 255, 220, 128) : Color(255, 146, 230, 255);
                draw_pill_chip(g, *F.chip, F.sf_center, utf8_to_wide(r.badge),
                               pad + list_w - 10.0f * sc, y + rh * 0.5f, 19.0f * sc, sc, bg, bd, fg);

                float px0 = pad + 14.0f * sc;
                float py0 = y + rh - 5.2f * sc;
                if (r.slider_steps > 0) {
                    float pip_gap = 3.0f * sc;
                    float pip_w = std::min(12.0f * sc, (82.0f * sc - (r.slider_steps - 1) * pip_gap) / static_cast<float>(r.slider_steps));
                    for (int k = 0; k < r.slider_steps; ++k) {
                        bool lit = (k <= r.slider_val);
                        Color lit_col = sel ? Color(255, 255, 206, 102) : Color(210, 98, 218, 255);
                        SolidBrush pbr(lit ? lit_col : Color(55, 255, 255, 255));
                        fill_round(g, pbr, px0 + k * (pip_w + pip_gap), py0, pip_w, 2.8f * sc, 1.4f * sc);
                    }
                } else {
                    float bar_w = 82.0f * sc;
                    SolidBrush tr(Color(55, 255, 255, 255));
                    fill_round(g, tr, px0, py0, bar_w, 2.8f * sc, 1.4f * sc);
                    float frac = std::clamp(r.slider_frac, 0.0f, 1.0f);
                    if (frac > 0.01f) {
                        SolidBrush fl(sel ? Color(255, 255, 206, 102) : Color(255, 98, 218, 255));
                        fill_round(g, fl, px0, py0, std::max(4.0f * sc, bar_w * frac), 2.8f * sc, 1.4f * sc);
                    }
                }
            } else {
                g.DrawString(utf8_to_wide(r.label).c_str(), -1, sel ? F.row_sel.get() : F.row.get(),
                             RectF(pad + 14.0f * sc, y, list_w * 0.66f, rh),
                             &F.sf_left, sel ? &white_br : &soft_br);
                if (!r.badge.empty()) {
                    Color bg(140, 34, 38, 52), bd(60, 255, 255, 255), fg(185, 178, 188, 208);
                    if (r.badge == "ON" || r.badge == "Auto") {
                        bg = Color(155, 18, 64, 44); bd = Color(130, 92, 236, 162); fg = Color(255, 120, 246, 182);
                    } else if (r.badge == "Bolt") {
                        bg = Color(155, 74, 54, 18); bd = Color(130, 255, 206, 102); fg = Color(255, 255, 218, 130);
                    }
                    draw_pill_chip(g, *F.chip, F.sf_center, utf8_to_wide(r.badge),
                                   pad + list_w - 10.0f * sc, y + rh * 0.5f, 19.0f * sc, sc, bg, bd, fg);
                }
            }
            y += opt_row_h;
        }
        y = list_top + static_cast<float>(vis_rows) * opt_row_h;

    } else if (s.tab == MainTab::Active) {
        // ---- ACTIVE MODS HEADER CARD ----
        const float info_h = 52.0f * sc;
        SolidBrush pbg(Color(195, 20, 24, 36));
        fill_round(g, pbg, pad, y, content_w, info_h, 10.0f * sc);
        Color hdr_acc = (s.active_count > 0) ? Color(255, 255, 108, 174) : Color(255, 92, 236, 162);
        Pen ppen(Color(75, hdr_acc.GetR(), hdr_acc.GetG(), hdr_acc.GetB()), 1.0f);
        stroke_round(g, ppen, pad, y, content_w, info_h, 10.0f * sc);

        std::string hdr_title = (s.active_count > 0)
            ? (std::to_string(s.active_count) + (s.active_count == 1 ? " ACTIVE MOD" : " ACTIVE MODS"))
            : "ALL MODS OFF (STOCK)";
        SolidBrush hdr_br(hdr_acc);
        g.DrawString(utf8_to_wide(hdr_title).c_str(), -1, F.micro.get(),
                     RectF(pad + 13.0f * sc, y + 8.0f * sc, content_w * 0.65f, 14.0f * sc), &F.sf_left, &hdr_br);
        if (!s.active_rows.empty()) {
            std::wstring cnt_str = utf8_to_wide(std::to_string(s.active_cursor + 1) + " / " +
                                                std::to_string(s.active_rows.size()));
            g.DrawString(cnt_str.c_str(), -1, F.micro.get(),
                         RectF(pad + content_w * 0.65f, y + 8.0f * sc, content_w * 0.35f - 13.0f * sc, 14.0f * sc),
                         &F.sf_right, &muted_br);
        }
        g.DrawString(L"Press Enter on any active mod to undo it, or Turn Off All", -1, F.sub.get(),
                     RectF(pad + 13.0f * sc, y + 24.0f * sc, content_w - 26.0f * sc, 20.0f * sc), &F.sf_left, &soft_br);
        y += info_h + 10.0f * sc;

        const float opt_row_h = 33.0f * sc;
        const int total_rows = static_cast<int>(s.active_rows.size());
        const int max_scroll = std::max(0, total_rows - kVisibleActiveRows);
        const int scroll = std::clamp(s.active_scroll, 0, max_scroll);
        const bool show_scroll = total_rows > kVisibleActiveRows;
        const float list_w = show_scroll ? (content_w - 9.0f * sc) : content_w;
        const float list_top = y;

        for (int vi = 0; vi < kVisibleActiveRows && (scroll + vi) < total_rows; ++vi) {
            int i = scroll + vi;
            bool sel = (i == s.active_cursor);
            float rh = opt_row_h - 3.0f * sc;
            bool is_all = (i == 0);
            draw_row_shell(pad, y, list_w, rh, sel, is_all ? Color(255, 255, 118, 134) : Color(255, 98, 218, 255));

            const auto& r = s.active_rows[i];
            g.DrawString(utf8_to_wide(r.label).c_str(), -1, sel ? F.row_sel.get() : F.row.get(),
                         RectF(pad + 14.0f * sc, y, list_w * 0.62f, rh),
                         &F.sf_left, sel ? &white_br : &soft_br);
            if (!r.sub.empty()) {
                g.DrawString(utf8_to_wide(r.sub).c_str(), -1, F.hint.get(),
                             RectF(pad + list_w * 0.56f, y, list_w * 0.25f, rh),
                             &F.sf_right, &muted_br);
            }
            if (!r.badge.empty()) {
                Color bg = is_all ? Color(165, 86, 26, 36) : Color(155, 74, 48, 20);
                Color bd = is_all ? Color(145, 255, 128, 138) : Color(135, 255, 206, 102);
                Color fg = is_all ? Color(255, 255, 182, 186) : Color(255, 255, 220, 128);
                if (r.badge == "None") {
                    bg = Color(140, 34, 38, 52); bd = Color(60, 255, 255, 255); fg = Color(185, 178, 188, 208);
                }
                draw_pill_chip(g, *F.chip, F.sf_center, utf8_to_wide(r.badge),
                               pad + list_w - 10.0f * sc, y + rh * 0.5f, 19.0f * sc, sc, bg, bd, fg);
            }
            y += opt_row_h;
        }
        if (s.active_count == 0) {
            g.DrawString(L"No active mods right now — enable toggles in other tabs to manage them here",
                         -1, F.sub.get(),
                         RectF(pad, list_top + opt_row_h * 2.5f, list_w, opt_row_h * 4.0f),
                         &F.sf_center, &muted_br);
        }

        if (show_scroll) {
            float track_x = W - pad - 4.0f * sc;
            float track_h = static_cast<float>(kVisibleActiveRows) * opt_row_h - 4.0f * sc;
            SolidBrush tr_br(Color(45, 255, 255, 255));
            fill_round(g, tr_br, track_x, list_top, 3.5f * sc, track_h, 2.0f * sc);
            float frac = static_cast<float>(kVisibleActiveRows) / static_cast<float>(total_rows);
            float thumb_h = std::max(20.0f * sc, track_h * frac);
            float pos_frac = std::clamp(static_cast<float>(scroll) / static_cast<float>(max_scroll), 0.0f, 1.0f);
            float thumb_y = list_top + (track_h - thumb_h) * pos_frac;
            SolidBrush th_br(Color(225, 255, 108, 174));
            fill_round(g, th_br, track_x, thumb_y, 3.5f * sc, thumb_h, 2.0f * sc);
        }
        y = list_top + static_cast<float>(kVisibleActiveRows) * opt_row_h;

    } else {
        // ---- MONEY 2x2 BALANCE CARDS ----
        const float bal_h = 92.0f * sc;
        const float tile_gap = 6.0f * sc;
        const float tile_w = (content_w - tile_gap) * 0.5f;
        const float tile_h = (bal_h - tile_gap) * 0.5f;

        if (s.balances.valid) {
            auto draw_bal = [&](int col, int row, const wchar_t* lbl, const std::string& val, Color col_fg) {
                float bx = pad + col * (tile_w + tile_gap);
                float by = y + row * (tile_h + tile_gap);
                SolidBrush tbg(Color(195, 20, 23, 35));
                fill_round(g, tbg, bx, by, tile_w, tile_h, 8.0f * sc);
                Pen tpen(Color(44, 255, 255, 255), 1.0f);
                stroke_round(g, tpen, bx, by, tile_w, tile_h, 8.0f * sc);
                g.DrawString(lbl, -1, F.micro.get(), RectF(bx + 10.0f * sc, by + 5.0f * sc, tile_w - 20.0f * sc, 13.0f * sc),
                             &F.sf_left, &muted_br);
                SolidBrush vbr(col_fg);
                g.DrawString(utf8_to_wide(val).c_str(), -1, F.stat_val.get(),
                             RectF(bx + 10.0f * sc, by + 18.0f * sc, tile_w - 20.0f * sc, 20.0f * sc),
                             &F.sf_left, &vbr);
            };
            draw_bal(0, 0, L"WALLET (CASH)", format_money(s.balances.cash), Color(255, 92, 236, 162));
            draw_bal(1, 0, L"BANK (BUCKME)", format_money(s.balances.bank), Color(255, 255, 206, 102));
            draw_bal(0, 1, L"STASH", format_money(s.balances.stash), Color(255, 236, 240, 252));
            draw_bal(1, 1, L"TOTAL NET", format_money(s.balances.total), Color(255, 255, 118, 182));
        } else {
            SolidBrush panel_br(Color(185, 20, 23, 35));
            fill_round(g, panel_br, pad, y, content_w, bal_h, 10.0f * sc);
            g.DrawString(L"Waiting for active story character...", -1, F.sub.get(),
                         RectF(pad, y, content_w, bal_h), &F.sf_center, &muted_br);
        }
        y += bal_h + 10.0f * sc;

        // Sub-bucket selector
        const float sub_tabs_h = 30.0f * sc;
        const wchar_t* bnames[3] = { L"WALLET", L"BANK (BUCKME)", L"STASH" };
        float gap = 5.0f * sc;
        float tw = (content_w - gap * 2.0f) / 3.0f;
        for (int i = 0; i < 3; ++i) {
            float tx = pad + i * (tw + gap);
            bool active = (static_cast<int>(s.money_bucket) == i);
            SolidBrush tbr(active ? Color(225, 34, 150, 104) : Color(165, 22, 25, 38));
            fill_round(g, tbr, tx, y, tw, sub_tabs_h, 7.0f * sc);
            Pen tpen(active ? Color(125, 118, 246, 186) : Color(40, 255, 255, 255), 1.0f);
            stroke_round(g, tpen, tx, y, tw, sub_tabs_h, 7.0f * sc);
            g.DrawString(bnames[i], -1, F.micro.get(), RectF(tx, y, tw, sub_tabs_h),
                         &F.sf_center, active ? &white_br : &muted_br);
        }
        y += sub_tabs_h + 10.0f * sc;

        const float mrow_h = 30.0f * sc;
        for (int i = 0; i < static_cast<int>(s.money_rows.size()); ++i) {
            bool sel = (i == s.money_cursor);
            float rh = mrow_h - 3.0f * sc;
            if (sel) draw_row_shell(pad, y, content_w, rh, true, Color(255, 92, 236, 162));
            g.DrawString(utf8_to_wide(s.money_rows[i].label).c_str(), -1, sel ? F.row_sel.get() : F.row.get(),
                         RectF(pad + 13.0f * sc, y, content_w * 0.66f, rh),
                         &F.sf_left, sel ? &white_br : &soft_br);
            if (!s.money_rows[i].badge.empty()) {
                g.DrawString(utf8_to_wide(s.money_rows[i].badge).c_str(), -1, F.hint.get(),
                             RectF(pad, y, content_w - 11.0f * sc, rh),
                             &F.sf_right, sel ? &gold_br : &muted_br);
            }
            y += mrow_h;
        }

        if (s.money_input_mode != MoneyInputMode::None) {
            y += 8.0f * sc;
            const float inp_h = 48.0f * sc;
            SolidBrush inp_bg(Color(240, 18, 22, 34));
            fill_round(g, inp_bg, pad, y, content_w, inp_h, 9.0f * sc);
            Pen inp_pen(Color(255, 255, 198, 92), std::max(1.2f, 1.4f * sc));
            stroke_round(g, inp_pen, pad, y, content_w, inp_h, 9.0f * sc);

            const wchar_t* prompt = (s.money_input_mode == MoneyInputMode::SetCustom)
                ? L"SET EXACT ($)" : L"ADD CUSTOM ($)";
            g.DrawString(prompt, -1, F.micro.get(),
                         RectF(pad + 12.0f * sc, y + 5.0f * sc, content_w - 24.0f * sc, 14.0f * sc),
                         &F.sf_left, &gold_br);

            std::string preview = s.money_digits.empty() ? "Type digits 0-9..." : ("$" + s.money_digits + "_");
            if (!s.money_digits.empty()) {
                int64_t parsed = 0;
                if (parse_positive_amount(s.money_digits, parsed)) preview = format_money(parsed) + "_";
            }
            g.DrawString(utf8_to_wide(preview).c_str(), -1, F.stat_val.get(),
                         RectF(pad + 12.0f * sc, y + 20.0f * sc, content_w - 24.0f * sc, 22.0f * sc),
                         &F.sf_left, s.money_digits.empty() ? &muted_br : &white_br);
            y += inp_h;
        }
    }

    // ---- STATUS TOAST BAR ----
    y += 10.0f * sc;
    SolidBrush st_bg(s.status_ok ? Color(150, 18, 50, 38) : Color(165, 76, 26, 34));
    fill_round(g, st_bg, pad, y, content_w, status_h, 8.0f * sc);
    Pen st_pen(s.status_ok ? Color(85, 92, 236, 162) : Color(110, 255, 128, 138), 1.0f);
    stroke_round(g, st_pen, pad, y, content_w, status_h, 8.0f * sc);

    float dot_sz = 6.5f * sc;
    SolidBrush dot_br(s.status_ok ? Color(255, 92, 236, 162) : Color(255, 255, 128, 138));
    g.FillEllipse(&dot_br, pad + 11.0f * sc, y + (status_h - dot_sz) * 0.5f, dot_sz, dot_sz);

    std::wstring st_txt = s.status_msg.empty() ? L"Ready" : utf8_to_wide(s.status_msg);
    SolidBrush st_fg(s.status_ok ? Color(255, 178, 248, 208) : Color(255, 255, 182, 186));
    g.DrawString(st_txt.c_str(), -1, F.hint.get(),
                 RectF(pad + 24.0f * sc, y, content_w - 34.0f * sc, status_h),
                 &F.sf_left, &st_fg);
    y += status_h + 8.0f * sc;

    // ---- FOOTER HINTS ----
    const wchar_t* footer = L"Up/Down Move  •  Enter Select  •  Tab Switch  •  F4 Close";
    if (s.tab == MainTab::Vehicles) {
        footer = s.searching_vehicles
            ? L"Type to Filter  •  Up/Down Pick  •  Enter Spawn  •  Esc Done"
            : L"/ Search  •  Left/Right Category  •  Enter Spawn  •  Tab Switch";
    } else if (s.tab == MainTab::CarMods) {
        footer = L"Up/Down/PgDn Scroll  •  Left/Right Adjust  •  Enter Apply  •  Tab Switch";
    } else if (s.tab == MainTab::Weapons) {
        footer = s.searching_weapons
            ? L"Type to Filter  •  Up/Down Pick  •  Enter Equip  •  Esc Done"
            : L"/ Search  •  Left/Right Category/Loadout  •  Enter Equip  •  Tab Switch";
    } else if (s.tab == MainTab::Player) {
        footer = L"Up/Down/PgDn Scroll  •  Left/Right Adjust  •  Enter Apply  •  Tab Switch";
    } else if (s.tab == MainTab::World) {
        footer = L"Up/Down Move  •  Left/Right Adjust  •  Enter Apply  •  Tab Switch";
    } else if (s.tab == MainTab::Active) {
        footer = L"Up/Down/PgDn Scroll  •  Enter Undo / Turn Off All  •  Tab Switch  •  F4 Close";
    } else if (s.money_input_mode != MoneyInputMode::None) {
        footer = L"0-9 Digits  •  Backspace Erase  •  Enter Apply  •  Esc Cancel";
    } else {
        footer = L"Left/Right Bucket  •  Up/Down Move  •  Enter Apply  •  Tab Switch";
    }
    g.DrawString(footer, -1, F.hint.get(), RectF(pad, y, content_w, footer_h), &F.sf_center, &muted_br);

    int margin = static_cast<int>(std::lround(26.0f * sc));
    int dst_x = std::max(static_cast<int>(game_rc.left) + margin,
                         static_cast<int>(game_rc.right) - card_w - margin);
    int dst_y = static_cast<int>(game_rc.top) + margin;

    POINT dst_pt = { dst_x, dst_y };
    SIZE dst_sz = { card_w, card_h };
    POINT src_pt = { 0, 0 };
    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.SourceConstantAlpha = static_cast<BYTE>(std::clamp(static_cast<int>(std::lround(alpha_f * 255.0f)), 0, 255));
    bf.AlphaFormat = AC_SRC_ALPHA;

    UpdateLayeredWindow(hwnd, nullptr, &dst_pt, &dst_sz, surf.mem_dc, &src_pt, 0, &bf, ULW_ALPHA);
}

} // namespace

MenuOverlay::~MenuOverlay() { stop(); }

bool MenuOverlay::start() {
    if (running_.exchange(true)) return true;
    wake_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    thread_ = CreateThread(nullptr, 0, &MenuOverlay::thread_proc, this, 0, nullptr);
    if (!thread_) {
        running_.store(false);
        if (wake_event_) { CloseHandle(wake_event_); wake_event_ = nullptr; }
        return false;
    }
    return true;
}

void MenuOverlay::stop() {
    if (!running_.exchange(false)) return;
    if (wake_event_) SetEvent(wake_event_);
    if (thread_) {
        WaitForSingleObject(thread_, 2000);
        CloseHandle(thread_);
        thread_ = nullptr;
    }
    if (wake_event_) { CloseHandle(wake_event_); wake_event_ = nullptr; }
}

void MenuOverlay::set_state(const MenuState& st) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        state_ = st;
        state_.render_seq = ++next_seq_;
    }
    if (wake_event_) SetEvent(wake_event_);
}

DWORD WINAPI MenuOverlay::thread_proc(LPVOID param) {
    static_cast<MenuOverlay*>(param)->ui_loop();
    return 0;
}

void MenuOverlay::ui_loop() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    enable_thread_hidpi();

    GdiplusStartupInput gdip_in;
    ULONG_PTR gdip_token = 0;
    if (GdiplusStartup(&gdip_token, &gdip_in, nullptr) != Ok) {
        Logger::write("overlay: GdiplusStartup failed");
        return;
    }

    static constexpr wchar_t kClassName[] = L"GTA6UnifiedModMenuOverlay";
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = overlay_wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
        kClassName, L"", WS_POPUP,
        0, 0, 1, 1, nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) {
        Logger::write("overlay: CreateWindowExW failed");
        GdiplusShutdown(gdip_token);
        return;
    }

    const DWORD my_pid = GetCurrentProcessId();
    {
    DibSurface surf;
    UiFonts fonts;
    HWND cached_game_hwnd = nullptr;
    bool shown = false;
    float alpha = 0.0f;
    ULONGLONG last_ms = GetTickCount64();

    // Strict dirty tracking: never re-render GDI+ or touch DWM when nothing changed
    uint64_t last_rendered_seq = 0;
    float last_rendered_alpha = -1.0f;
    RECT last_rendered_rc{};

    while (running_.load(std::memory_order_relaxed)) {
        MSG msg{};
        while (PeekMessageW(&msg, hwnd, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        MenuState s;
        {
            std::lock_guard<std::mutex> lk(mu_);
            s = state_;
        }

        // Completely idle while closed: free DIB RAM and sleep INFINITE (0% CPU)
        if (!s.open && alpha <= 0.005f) {
            if (shown) {
                ShowWindow(hwnd, SW_HIDE);
                shown = false;
                last_rendered_alpha = -1.0f;
            }
            if (surf.dib) surf.release();
            MsgWaitForMultipleObjects(1, &wake_event_, FALSE, INFINITE, QS_ALLINPUT);
            last_ms = GetTickCount64();
            continue;
        }

        ULONGLONG now = GetTickCount64();
        float dt = std::clamp(static_cast<float>(now - last_ms) / 1000.0f, 0.001f, 0.1f);
        last_ms = now;

        HWND game_hwnd = resolve_game_window(cached_game_hwnd, my_pid);
        bool focused = (game_hwnd != nullptr) && (GetForegroundWindow() == game_hwnd);
        bool want = s.open && focused;

        float target = want ? 1.0f : 0.0f;
        if (alpha < target) alpha = std::min(target, alpha + dt / 0.10f);
        else if (alpha > target) alpha = std::max(target, alpha - dt / 0.11f);

        if (alpha <= 0.005f || !game_hwnd) {
            if (shown) {
                ShowWindow(hwnd, SW_HIDE);
                shown = false;
                last_rendered_alpha = -1.0f;
            }
            MsgWaitForMultipleObjects(1, &wake_event_, FALSE, s.open ? 250 : INFINITE, QS_ALLINPUT);
            last_ms = GetTickCount64();
            continue;
        }

        RECT rc{};
        POINT tl{0, 0};
        if (GetClientRect(game_hwnd, &rc) && ClientToScreen(game_hwnd, &tl)) {
            RECT screen_rc{tl.x, tl.y, tl.x + rc.right, tl.y + rc.bottom};
            bool dirty = (s.render_seq != last_rendered_seq) ||
                         (std::fabs(alpha - last_rendered_alpha) > 0.004f) ||
                         (std::memcmp(&screen_rc, &last_rendered_rc, sizeof(RECT)) != 0);
            if (dirty) {
                render_menu(hwnd, surf, fonts, s, screen_rc, alpha);
                last_rendered_seq = s.render_seq;
                last_rendered_alpha = alpha;
                last_rendered_rc = screen_rc;
            }
            if (!shown) {
                SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                shown = true;
            }
        }

        bool animating = (std::fabs(alpha - target) > 0.004f);
        MsgWaitForMultipleObjects(1, &wake_event_, FALSE, animating ? 16 : 250, QS_ALLINPUT);
    }

    fonts.release();
    surf.release();
    }
    DestroyWindow(hwnd);
    UnregisterClassW(kClassName, wc.hInstance);
    GdiplusShutdown(gdip_token);
}

} // namespace mm
