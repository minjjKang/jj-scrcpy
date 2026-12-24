#define UNICODE
#define _UNICODE
#include "win_host.h"

#include <commctrl.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "events.h"
#include "fluent.h"
#include "util/log.h"
#include "util/str.h"

#ifndef WM_DPICHANGED
# define WM_DPICHANGED 0x02E0
#endif
#define TRAY_CALLBACK (WM_APP + 1)
#define BAR_CLASS L"JjScrcpyBar"
#define CANVAS_CLASS L"JjScrcpyCanvas"
#define PANEL_CLASS L"JjScrcpyPanel"
#define PANEL_MID_CLASS L"JjScrcpyPanelMid"
#define SEP_CLASS L"JjScrcpySep"
#define STATUSBAR_CLASS L"JjScrcpyStatusBar"
#define CMD_DIALOG_CLASS L"JjScrcpyCmdDialog"
#define BAR_HEIGHT_DIP 52
#define STATUSBAR_HEIGHT_DIP 32
#define PANEL_WIDTH_DIP 210
#define PANEL_HEADER_DIP 44
#define SEP_HEIGHT_DIP 12

enum { MENU_VISIBLE = 1, MENU_RECONNECT, MENU_UPDATE, MENU_EXIT, MENU_DEVICE };
enum { ID_CMD_BASE = 2100 };
enum {
    CTX_RUN = 4001,
    CTX_EDIT,
    CTX_PIN_TOP,
    CTX_PIN_BOT,
    CTX_PIN_NONE,
    CTX_INS_SEP_BELOW,
    CTX_ADD_CMD,
    CTX_ADD_SEP,
    CTX_MANAGE,
    CTX_DELETE,
};
enum {
    IDC_CMD_LIST = 3001,
    IDC_CMD_NAME,
    IDC_CMD_TEXT,
    IDC_CMD_PIN,
    IDC_CMD_BTN_UP,
    IDC_CMD_BTN_DOWN,
    IDC_CMD_BTN_SEP,
    IDC_CMD_BTN_ADD,
    IDC_CMD_BTN_SAVE,
    IDC_CMD_BTN_DELETE,
    IDC_CMD_BTN_RUN,
    IDC_CMD_BTN_CLOSE,
};

struct cmd_ui_item {
    HWND hwnd;
    enum sc_cmd_kind kind;
    enum sc_cmd_pin pin;
};

struct sc_win_host {
    HWND hwnd, bar_hwnd, canvas_hwnd, combo_hwnd, tooltip_hwnd;
    HWND refresh_hwnd, toggle_hwnd, statusbar_hwnd;
    HWND panel_hwnd, panel_mid_hwnd, panel_title_hwnd, panel_empty_hwnd, add_hwnd;
    struct cmd_ui_item *cmd_items;
    size_t cmd_count;
    bool panel_expanded;
    int panel_scroll_y;
    int panel_mid_content_h;
    int panel_div_top_y;
    int panel_div_bot_y;
    wchar_t statusbar_text[256];
    bool statusbar_error;
    UINT activate, shutdown_msg, taskbar;
    struct sc_fluent_theme theme;
    ULONG_PTR gdiplus;
    enum sc_fsm_state connection;
    bool fullscreen;
    bool lock_aspect;
    bool update_available;
    bool update_downloading;
    char update_version[32];
    int content_w, content_h;
    int initial_x, initial_y;
    RECT saved_rect;
    LONG_PTR saved_style;
    NOTIFYICONDATAW tray;
    char target[128], model[128];
    char (*serials)[128];
    size_t count;
};

HWND
sc_win_host_get_hwnd(struct sc_win_host *h) {
    return h->hwnd;
}

HWND
sc_win_host_get_canvas_hwnd(struct sc_win_host *h) {
    return h->canvas_hwnd;
}

HWND
sc_win_host_get_combo_hwnd(struct sc_win_host *h) {
    return h->combo_hwnd;
}

HWND
sc_win_host_get_panel_hwnd(struct sc_win_host *h) {
    return h->panel_hwnd;
}

HWND
sc_win_host_get_statusbar_hwnd(struct sc_win_host *h) {
    return h->statusbar_hwnd;
}

bool
sc_win_host_is_panel_expanded(struct sc_win_host *h) {
    return h->panel_expanded;
}

void
sc_win_host_get_settings(struct sc_win_host *h, struct sc_ui_settings *out) {
    if (!out) {
        return;
    }
    *out = (struct sc_ui_settings) {0};
    if (!h || !h->hwnd) {
        return;
    }
    out->panel_expanded = h->panel_expanded;
    WINDOWPLACEMENT wp = {.length = sizeof(wp)};
    if (GetWindowPlacement(h->hwnd, &wp)) {
        int w = wp.rcNormalPosition.right - wp.rcNormalPosition.left;
        int ht = wp.rcNormalPosition.bottom - wp.rcNormalPosition.top;
        if (w >= 200 && ht >= 150) {
            out->window_w = w;
            out->window_h = ht;
            out->has_window_size = true;
        }
    }
}

void
sc_win_host_set_status_bar(struct sc_win_host *h, const char *text,
                           bool is_error) {
    if (!h || !h->statusbar_hwnd) {
        return;
    }
    h->statusbar_error = is_error;
    if (text && *text) {
        wchar_t *wtext = sc_str_to_wchars(text);
        if (wtext) {
            wcsncpy(h->statusbar_text, wtext,
                    ARRAY_LEN(h->statusbar_text) - 1);
            h->statusbar_text[ARRAY_LEN(h->statusbar_text) - 1] = L'\0';
            free(wtext);
        } else {
            h->statusbar_text[0] = L'\0';
        }
    } else {
        h->statusbar_text[0] = L'\0';
    }
    InvalidateRect(h->statusbar_hwnd, NULL, FALSE);
}

static int
px(struct sc_win_host *h, int n) {
    return MulDiv(n, (int) h->theme.dpi, 96);
}

static int
active_panel_width(struct sc_win_host *h) {
    return (h->panel_expanded && !h->fullscreen) ? px(h, PANEL_WIDTH_DIP) : 0;
}

static int
active_statusbar_height(struct sc_win_host *h) {
    return h->fullscreen ? 0 : px(h, STATUSBAR_HEIGHT_DIP);
}

static RECT
monitor_rect(HWND hwnd, bool full) {
    MONITORINFO mi = {.cbSize = sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
    return full ? mi.rcMonitor : mi.rcWork;
}

static int
zone_items_height(struct sc_win_host *h, enum sc_cmd_pin pin, size_t *out_n) {
    int item_h = px(h, 36);
    int sep_h = px(h, SEP_HEIGHT_DIP);
    int item_gap = px(h, 6);
    size_t n = 0;
    int total = 0;
    for (size_t i = 0; i < h->cmd_count; ++i) {
        if (h->cmd_items[i].pin != pin) {
            continue;
        }
        if (n > 0) {
            total += item_gap;
        }
        total += (h->cmd_items[i].kind == SC_CMD_KIND_SEPARATOR) ? sep_h : item_h;
        ++n;
    }
    if (out_n) {
        *out_n = n;
    }
    return total;
}

static void
layout_panel_contents(struct sc_win_host *h) {
    if (!h->panel_hwnd || !h->panel_mid_hwnd) {
        return;
    }
    RECT rc;
    GetClientRect(h->panel_hwnd, &rc);
    int pw = rc.right;
    int ph = rc.bottom;
    int pad = px(h, 12);
    int pad_v = px(h, 6);
    int header = px(h, PANEL_HEADER_DIP);
    int item_h = px(h, 36);
    int sep_h = px(h, SEP_HEIGHT_DIP);
    int item_gap = px(h, 6);
    int outer_x = pad + 1;
    int outer_w = MAX(1, pw - pad * 2 - 1);

    int button = px(h, 30);
    int title_w = outer_w - button;
    MoveWindow(h->panel_title_hwnd, outer_x, 0, title_w, header, TRUE);
    ShowWindow(h->add_hwnd, h->cmd_count ? SW_SHOW : SW_HIDE);
    MoveWindow(h->add_hwnd, outer_x + title_w, (header - button) / 2,
               button, button, TRUE);

    size_t top_n = 0, mid_n = 0, bot_n = 0;
    int top_items_h = zone_items_height(h, SC_CMD_PIN_TOP, &top_n);
    int mid_items_h = zone_items_height(h, SC_CMD_PIN_NONE, &mid_n);
    int bot_items_h = zone_items_height(h, SC_CMD_PIN_BOTTOM, &bot_n);

    int mid_top = header;
    h->panel_div_top_y = 0;
    if (top_n > 0) {
        int y = header + pad_v;
        for (size_t i = 0; i < h->cmd_count; ++i) {
            if (h->cmd_items[i].pin != SC_CMD_PIN_TOP) {
                continue;
            }
            int ih = (h->cmd_items[i].kind == SC_CMD_KIND_SEPARATOR)
                   ? sep_h : item_h;
            MoveWindow(h->cmd_items[i].hwnd, outer_x, y, outer_w, ih, TRUE);
            y += ih + item_gap;
        }
        h->panel_div_top_y = header + pad_v + top_items_h + pad_v;
        mid_top = h->panel_div_top_y + 1;
    }

    int mid_bot = ph;
    h->panel_div_bot_y = 0;
    if (bot_n > 0) {
        int bot_zone_h = bot_items_h + pad_v * 2;
        int div_y = MAX(mid_top, ph - bot_zone_h - 1);
        h->panel_div_bot_y = div_y;
        mid_bot = div_y;
        int y = div_y + 1 + pad_v;
        for (size_t i = 0; i < h->cmd_count; ++i) {
            if (h->cmd_items[i].pin != SC_CMD_PIN_BOTTOM) {
                continue;
            }
            int ih = (h->cmd_items[i].kind == SC_CMD_KIND_SEPARATOR)
                   ? sep_h : item_h;
            MoveWindow(h->cmd_items[i].hwnd, outer_x, y, outer_w, ih, TRUE);
            y += ih + item_gap;
        }
    }

    int mid_w = MAX(1, pw - 1);
    int mid_h = MAX(0, mid_bot - mid_top);
    MoveWindow(h->panel_mid_hwnd, 1, mid_top, mid_w, mid_h, TRUE);

    int total_mid = (mid_n > 0) ? (mid_items_h + pad_v * 2)
                  : (h->cmd_count == 0 ? px(h, 52) : pad_v * 2);
    h->panel_mid_content_h = total_mid;

    int max_scroll = MAX(0, total_mid - mid_h);
    if (h->panel_scroll_y > max_scroll) {
        h->panel_scroll_y = max_scroll;
    }
    if (h->panel_scroll_y < 0) {
        h->panel_scroll_y = 0;
    }

    SCROLLINFO si = {
        .cbSize = sizeof(si),
        .fMask = SIF_RANGE | SIF_PAGE | SIF_POS,
        .nMin = 0,
        .nMax = MAX(0, total_mid - 1),
        .nPage = (UINT) MAX(1, mid_h),
        .nPos = h->panel_scroll_y,
    };
    SetScrollInfo(h->panel_mid_hwnd, SB_VERT, &si, TRUE);

    RECT mid_rc;
    GetClientRect(h->panel_mid_hwnd, &mid_rc);
    int inner_w = MAX(1, mid_rc.right - pad * 2);

    if (h->cmd_count == 0) {
        ShowWindow(h->panel_empty_hwnd, SW_SHOW);
        MoveWindow(h->panel_empty_hwnd, pad, pad_v - h->panel_scroll_y,
                   inner_w, item_h, TRUE);
    } else {
        ShowWindow(h->panel_empty_hwnd, SW_HIDE);
        int y = pad_v - h->panel_scroll_y;
        for (size_t i = 0; i < h->cmd_count; ++i) {
            if (h->cmd_items[i].pin != SC_CMD_PIN_NONE) {
                continue;
            }
            int ih = (h->cmd_items[i].kind == SC_CMD_KIND_SEPARATOR)
                   ? sep_h : item_h;
            MoveWindow(h->cmd_items[i].hwnd, pad, y, inner_w, ih, TRUE);
            y += ih + item_gap;
        }
    }
    InvalidateRect(h->panel_mid_hwnd, NULL, TRUE);
    InvalidateRect(h->panel_hwnd, NULL, TRUE);
}

static void
layout(struct sc_win_host *h) {
    if (!h->canvas_hwnd || IsIconic(h->hwnd)) {
        return;
    }
    RECT rc;
    GetClientRect(h->hwnd, &rc);
    int w = rc.right;
    int bar = h->fullscreen ? 0 : px(h, BAR_HEIGHT_DIP);
    int sb_h = active_statusbar_height(h);
    int panel_w = active_panel_width(h);
    if (bar) {
        int pad = px(h, 12);
        int gap = px(h, 6);
        int button = px(h, 32);
        int y = (bar - button) / 2;
        int toggle_x = w - pad - button;
        int refresh_x = toggle_x - button - px(h, 17);
        int combo = MAX(1, refresh_x - gap - pad);
        MoveWindow(h->bar_hwnd, 0, 0, w, bar, TRUE);
        MoveWindow(h->combo_hwnd, pad, y, combo, px(h, 300), TRUE);
        MoveWindow(h->refresh_hwnd, refresh_x, y, button, button, TRUE);
        MoveWindow(h->toggle_hwnd, toggle_x, y, button, button, TRUE);
        InvalidateRect(h->bar_hwnd, NULL, FALSE);
    }
    int body_h = MAX(1, rc.bottom - bar - sb_h);
    int canvas_w = MAX(1, w - panel_w);
    MoveWindow(h->canvas_hwnd, 0, bar, canvas_w, body_h, TRUE);
    if (panel_w > 0) {
        ShowWindow(h->panel_hwnd, SW_SHOW);
        MoveWindow(h->panel_hwnd, canvas_w, bar, panel_w, body_h, TRUE);
        layout_panel_contents(h);
    } else {
        ShowWindow(h->panel_hwnd, SW_HIDE);
    }
    if (h->statusbar_hwnd) {
        if (sb_h > 0) {
            ShowWindow(h->statusbar_hwnd, SW_SHOW);
            MoveWindow(h->statusbar_hwnd, 0, bar + body_h, w, sb_h, TRUE);
            InvalidateRect(h->statusbar_hwnd, NULL, FALSE);
        } else {
            ShowWindow(h->statusbar_hwnd, SW_HIDE);
        }
    }
}

static void
size_combo(HWND combo, UINT dpi) {
    SendMessageW(combo, CB_SETITEMHEIGHT, 0, MulDiv(34, dpi, 96));
    SendMessageW(combo, CB_SETITEMHEIGHT, -1, MulDiv(32, dpi, 96) - 6);
}

static void
set_dpi(struct sc_win_host *h, UINT dpi) {
    struct sc_fluent_theme old = h->theme;
    sc_fluent_set_dpi(&h->theme, dpi);
    SendMessageW(h->combo_hwnd, WM_SETFONT, (WPARAM) h->theme.body, FALSE);
    size_combo(h->combo_hwnd, dpi);
    SendMessageW(h->panel_title_hwnd, WM_SETFONT, (WPARAM) h->theme.heading, FALSE);
    sc_fluent_destroy_fonts(&old);
    layout(h);
}

static void
focus_canvas(struct sc_win_host *h) {
    if (h->canvas_hwnd && !SendMessageW(h->combo_hwnd, CB_GETDROPPEDSTATE, 0, 0)) {
        SetFocus(h->canvas_hwnd);
    }
}

static void
toggle_panel(struct sc_win_host *h) {
    bool expand = !h->panel_expanded;
    h->panel_expanded = expand;
    SetWindowTextW(h->toggle_hwnd, expand ? L"Hide commands" : L"Show commands");
    InvalidateRect(h->toggle_hwnd, NULL, FALSE);

    if (!h->fullscreen && !IsZoomed(h->hwnd) && !IsIconic(h->hwnd)) {
        RECT r;
        GetWindowRect(h->hwnd, &r);
        RECT work = monitor_rect(h->hwnd, false);
        int delta = px(h, PANEL_WIDTH_DIP);
        int cur_w = r.right - r.left;
        int cur_h = r.bottom - r.top;
        int new_w = expand ? cur_w + delta : MAX(px(h, 260), cur_w - delta);
        int max_w = work.right - work.left;
        if (new_w > max_w) {
            new_w = max_w;
        }
        int new_x = CLAMP(r.left, work.left, work.right - new_w);
        SetWindowPos(h->hwnd, NULL, new_x, r.top, new_w, cur_h,
                     SWP_NOZORDER | SWP_NOACTIVATE);
    }
    layout(h);
    focus_canvas(h);
    sc_push_event(SC_EVENT_UI_SETTINGS_CHANGED);
}

static void
select_device(struct sc_win_host *h, size_t index) {
    if (index < h->count) {
        char *serial = strdup(h->serials[index]);
        if (serial && !sc_push_event_with_data(SC_EVENT_UI_SELECT_DEVICE, serial)) {
            free(serial);
        }
    }
}

static void
theme_scrollbars(HWND control, const struct sc_fluent_colors *colors) {
    SetWindowTheme(control, colors->dark ? L"DarkMode_Explorer" : NULL, NULL);
}

static void
add_tooltip(struct sc_win_host *h, HWND control, wchar_t *text) {
    TOOLINFOW info = {
        .cbSize = sizeof(info), .uFlags = TTF_IDISHWND | TTF_SUBCLASS,
        .hwnd = h->hwnd, .uId = (UINT_PTR) control, .lpszText = text,
    };
    SendMessageW(h->tooltip_hwnd, TTM_ADDTOOLW, 0, (LPARAM) &info);
}

static bool
is_hot(HWND hwnd) {
    TRACKMOUSEEVENT track = {sizeof(track), TME_QUERY, hwnd, 0};
    return TrackMouseEvent(&track) && (track.dwFlags & TME_LEAVE)
        && track.hwndTrack == hwnd;
}

static void
paint_combo(HWND hwnd, HDC dc, const struct sc_fluent_theme *t) {
    const struct sc_fluent_colors *c = &t->colors;
    RECT rc;
    GetClientRect(hwnd, &rc);
    bool focused = GetFocus() == hwnd;
    FillRect(dc, &rc, sc_fluent_brush(dc, c->background));
    sc_fluent_round_rect(dc, rc, MulDiv(5, t->dpi, 96),
                        is_hot(hwnd) ? c->hover : c->surface,
                        focused ? c->accent : c->stroke);

    int inset = MulDiv(32, t->dpi, 96);
    RECT icon = rc;
    icon.left = rc.right - inset;
    sc_fluent_text(dc, t->small_icon, c->secondary, icon, L"\ue70d", DT_CENTER);
    rc.right -= inset;
    // Only the device selector has no dialog control ID.
    if (!GetDlgCtrlID(hwnd)) {
        icon.left = 0;
        icon.right = inset;
        sc_fluent_text(dc, t->icon, c->text, icon, L"\ue8ea", DT_CENTER);
        rc.left = inset;
    } else {
        rc.left = MulDiv(10, t->dpi, 96);
    }
    wchar_t label[384];
    GetWindowTextW(hwnd, label, ARRAY_LEN(label));
    sc_fluent_text(dc, t->body, c->text, rc, label, DT_LEFT);
}

// Let the native controls retain capture, accessibility, and keyboard handling.
static LRESULT CALLBACK
control_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id,
             DWORD_PTR data) {
    switch (msg) {
        case WM_MOUSEMOVE:
            if (!is_hot(hwnd)) {
                TRACKMOUSEEVENT track = {sizeof(track), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&track);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            break;
        case WM_MOUSELEAVE:
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
            InvalidateRect(hwnd, NULL, FALSE);
            break;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
        case WM_PRINTCLIENT:
            if (data) {
                PAINTSTRUCT ps;
                HDC dc = wp ? (HDC) wp : BeginPaint(hwnd, &ps);
                paint_combo(hwnd, dc, (void *) data);
                if (!wp) {
                    EndPaint(hwnd, &ps);
                }
                return 0;
            }
            break;
        case WM_NCDESTROY:
            RemoveWindowSubclass(hwnd, control_proc, id);
            break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

static void
track_control(HWND hwnd, struct sc_fluent_theme *combo_theme) {
    SetWindowSubclass(hwnd, control_proc, 1, (DWORD_PTR) combo_theme);
}

static void
draw_list_item(const struct sc_fluent_theme *t, const DRAWITEMSTRUCT *di) {
    if (di->itemState & ODS_COMBOBOXEDIT) {
        // The combo also paints its selection directly outside WM_PAINT.
        InvalidateRect(di->hwndItem, NULL, FALSE);
        return;
    }
    if (di->itemID == (UINT) -1) {
        return;
    }
    const struct sc_fluent_colors *c = &t->colors;
    bool combo = di->CtlType == ODT_COMBOBOX;
    bool selected = di->itemState & ODS_SELECTED;
    HDC dc = di->hDC;
    RECT rc = di->rcItem;
    FillRect(dc, &rc, sc_fluent_brush(dc, c->surface));
    if (selected) {
        InflateRect(&rc, -2, -1);
        sc_fluent_round_rect(dc, rc, MulDiv(4, t->dpi, 96), c->selected, c->selected);
        RECT mark = rc;
        InflateRect(&mark, 0, MulDiv(-6, t->dpi, 96));
        mark.right = mark.left + MulDiv(3, t->dpi, 96);
        FillRect(dc, &mark, sc_fluent_brush(dc, c->accent));
    }
    wchar_t label[384];
    UINT length_msg = combo ? CB_GETLBTEXTLEN : LB_GETTEXTLEN;
    UINT text_msg = combo ? CB_GETLBTEXT : LB_GETTEXT;
    LRESULT n = SendMessageW(di->hwndItem, length_msg, di->itemID, 0);
    if (n >= 0 && (size_t) n < ARRAY_LEN(label)) {
        SendMessageW(di->hwndItem, text_msg, di->itemID, (LPARAM) label);
        rc.left = di->rcItem.left + MulDiv(12, t->dpi, 96);
        rc.right -= MulDiv(8, t->dpi, 96);
        COLORREF fg = selected && c->high_contrast ? c->on_accent : c->text;
        sc_fluent_text(dc, t->body, fg, rc, label, DT_LEFT);
    }
}

static void
draw_button(const struct sc_fluent_theme *t, const DRAWITEMSTRUCT *di,
            const wchar_t *glyph, bool active, bool primary, bool command) {
    const struct sc_fluent_colors *c = &t->colors;
    HDC dc = di->hDC;
    RECT rc = di->rcItem;
    bool disabled = di->itemState & ODS_DISABLED;
    bool down = di->itemState & ODS_SELECTED;
    bool hot = !disabled && is_hot(di->hwndItem);
    COLORREF bg = down ? c->pressed : hot ? c->hover : c->surface;
    COLORREF fg = disabled ? c->disabled : c->text;
    COLORREF border = c->stroke;
    if (primary && !disabled) {
        bg = c->accent;
        if (!c->high_contrast && (down || hot)) {
            bg = c->dark ? (down ? RGB(56, 165, 215) : RGB(79, 189, 239))
                         : (down ? RGB(0, 75, 148) : RGB(0, 92, 172));
        }
        fg = c->on_accent;
        border = bg;
    } else if (glyph) {
        if (active) {
            bg = down ? c->pressed : hot ? c->hover : c->selected;
            fg = c->high_contrast ? (bg == c->selected ? c->on_accent : c->text)
                                  : c->accent;
        } else if (!hot && !down) {
            bg = c->background;
        }
        border = bg;
    }
    if ((di->itemState & ODS_FOCUS) && !(di->itemState & ODS_NOFOCUSRECT)) {
        border = c->text;
    }
    FillRect(dc, &rc, sc_fluent_brush(dc, c->background));
    if (bg != c->background || border != bg) {
        sc_fluent_round_rect(dc, rc, MulDiv(5, t->dpi, 96), bg, border);
    }
    if (down) {
        OffsetRect(&rc, 0, 1);
    }
    if (glyph) {
        sc_fluent_text(dc, t->icon, fg, rc, glyph, DT_CENTER);
        return;
    }
    wchar_t label[256];
    GetWindowTextW(di->hwndItem, label, ARRAY_LEN(label));
    if (command) {
        RECT icon = rc;
        icon.right = MulDiv(34, t->dpi, 96);
        sc_fluent_text(dc, t->small_icon, c->high_contrast ? fg : c->accent,
                       icon, L"\ue768", DT_CENTER);
        rc.left = icon.right;
        rc.right -= MulDiv(10, t->dpi, 96);
    }
    sc_fluent_text(dc, t->body, fg, rc, label, command ? DT_LEFT : DT_CENTER);
}

static LRESULT
draw_host_control(struct sc_win_host *h, const DRAWITEMSTRUCT *di) {
    if (di->CtlType == ODT_COMBOBOX) {
        draw_list_item(&h->theme, di);
    } else {
        HWND btn = di->hwndItem;
        const wchar_t *glyph = btn == h->refresh_hwnd ? L"\ue72c"
                             : btn == h->toggle_hwnd ? L"\ue8a0"
                             : btn == h->add_hwnd ? L"\ue710" : NULL;
        draw_button(&h->theme, di, glyph, btn == h->toggle_hwnd && h->panel_expanded,
                    false, di->CtlID >= ID_CMD_BASE);
    }
    return TRUE;
}

static LRESULT CALLBACK
bar_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    struct sc_win_host *h = (void *) GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!h) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    switch (msg) {
        case WM_COMMAND:
            if ((HWND) lp == h->combo_hwnd) {
                if (HIWORD(wp) == CBN_SELENDOK) {
                    select_device(h, SendMessageW(h->combo_hwnd, CB_GETCURSEL, 0, 0));
                    SetFocus(h->canvas_hwnd);
                } else if (HIWORD(wp) == CBN_CLOSEUP) {
                    SetFocus(h->canvas_hwnd);
                }
            } else if ((HWND) lp == h->refresh_hwnd && HIWORD(wp) == BN_CLICKED) {
                sc_push_event(SC_EVENT_UI_RECONNECT);
                focus_canvas(h);
            } else if ((HWND) lp == h->toggle_hwnd && HIWORD(wp) == BN_CLICKED) {
                toggle_panel(h);
            }
            return 0;
        case WM_DRAWITEM:
            return draw_host_control(h, (void *) lp);
        case WM_CTLCOLORLISTBOX:
            return (LRESULT) sc_fluent_brush((HDC) wp, h->theme.colors.surface);
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            FillRect(dc, &rc, sc_fluent_brush(dc, h->theme.colors.background));
            int x = rc.right - px(h, 52);
            RECT divider = {x, px(h, 16), x + 1, rc.bottom - px(h, 16)};
            FillRect(dc, &divider, sc_fluent_brush(dc, h->theme.colors.stroke));
            rc.top = rc.bottom - 1;
            SetDCBrushColor(dc, h->theme.colors.stroke);
            FillRect(dc, &rc, GetStockObject(DC_BRUSH));
            EndPaint(hwnd, &ps);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK
statusbar_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    struct sc_win_host *h = (void *) GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!h) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            const struct sc_fluent_colors *c = &h->theme.colors;
            COLORREF bg = h->statusbar_error ? c->error_bg : c->background;
            FillRect(dc, &rc, sc_fluent_brush(dc, bg));
            RECT div = {0, 0, rc.right, 1};
            FillRect(dc, &div, sc_fluent_brush(dc, c->stroke));

            bool online = h->connection == SC_FSM_STREAMING;
            bool busy = h->connection == SC_FSM_CONNECTING;
            const wchar_t *state = online ? L"Connected" : busy ? L"Connecting\u2026"
                                                               : L"Disconnected";
            COLORREF dot = online ? c->success : busy ? c->accent : c->disabled;
            int r = px(h, 4), y = rc.bottom / 2;
            RECT indicator = {px(h, 13), y - r, px(h, 13) + 2 * r, y + r};
            sc_fluent_round_rect(dc, indicator, r - 1, dot, dot);
            rc.left = px(h, 28);
            rc.right -= px(h, 12);
            sc_fluent_text(dc, h->theme.caption, c->secondary, rc, state, DT_LEFT);
            rc.left = px(h, 116);
            COLORREF fg = h->statusbar_error ? c->error : c->secondary;
            sc_fluent_text(dc, h->theme.caption, fg, rc, h->statusbar_text, DT_RIGHT);
            EndPaint(hwnd, &ps);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK
sep_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    struct sc_win_host *h = (void *) GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!h) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            FillRect(dc, &rc, sc_fluent_brush(dc, h->theme.colors.background));
            int y = rc.bottom / 2;
            int inset = px(h, 2);
            RECT line = {inset, y, MAX(inset, rc.right - inset), y + 1};
            SetDCBrushColor(dc, h->theme.colors.stroke);
            FillRect(dc, &line, GetStockObject(DC_BRUSH));
            EndPaint(hwnd, &ps);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void
scroll_panel_to(struct sc_win_host *h, int new_pos) {
    if (!h->panel_mid_hwnd) {
        return;
    }
    RECT rc;
    GetClientRect(h->panel_mid_hwnd, &rc);
    int max_scroll = MAX(0, h->panel_mid_content_h - rc.bottom);
    new_pos = CLAMP(new_pos, 0, max_scroll);
    if (new_pos != h->panel_scroll_y) {
        h->panel_scroll_y = new_pos;
        layout_panel_contents(h);
    }
}

static int
find_cmd_item_index(struct sc_win_host *h, HWND target) {
    if (!target) {
        return -1;
    }
    for (size_t i = 0; i < h->cmd_count; ++i) {
        if (h->cmd_items[i].hwnd == target) {
            return (int) i;
        }
    }
    return -1;
}

static void
show_panel_context_menu(struct sc_win_host *h, HWND target_hwnd, LPARAM lp,
                        enum sc_cmd_pin default_pin) {
    int idx = find_cmd_item_index(h, target_hwnd);
    POINT pt;
    if (lp == (LPARAM) -1) {
        HWND anchor = (target_hwnd && IsWindow(target_hwnd))
                    ? target_hwnd : h->panel_hwnd;
        RECT r;
        GetWindowRect(anchor, &r);
        pt.x = (r.left + r.right) / 2;
        pt.y = (r.top + r.bottom) / 2;
    } else {
        pt.x = (short) LOWORD(lp);
        pt.y = (short) HIWORD(lp);
    }

    HMENU menu = CreatePopupMenu();
    if (!menu) {
        return;
    }
    enum sc_cmd_pin item_pin = default_pin;
    if (idx >= 0) {
        item_pin = h->cmd_items[idx].pin;
        UINT pin_cmd = (item_pin == SC_CMD_PIN_TOP) ? CTX_PIN_TOP
                     : (item_pin == SC_CMD_PIN_BOTTOM) ? CTX_PIN_BOT
                     : CTX_PIN_NONE;
        if (h->cmd_items[idx].kind == SC_CMD_KIND_COMMAND) {
            AppendMenuW(menu, MF_STRING, CTX_RUN, L"Run");
            AppendMenuW(menu, MF_STRING, CTX_EDIT, L"Edit...");
            AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
            AppendMenuW(menu, MF_STRING, CTX_PIN_TOP, L"Pin to Top");
            AppendMenuW(menu, MF_STRING, CTX_PIN_BOT, L"Pin to Bottom");
            AppendMenuW(menu, MF_STRING, CTX_PIN_NONE, L"Unpin (Scrollable)");
            CheckMenuRadioItem(menu, CTX_PIN_TOP, CTX_PIN_NONE, pin_cmd,
                               MF_BYCOMMAND);
            AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
            AppendMenuW(menu, MF_STRING, CTX_INS_SEP_BELOW,
                        L"Insert Separator Below");
            AppendMenuW(menu, MF_STRING, CTX_ADD_CMD, L"Add Command...");
            AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
            AppendMenuW(menu, MF_STRING, CTX_DELETE, L"Delete");
        } else {
            AppendMenuW(menu, MF_STRING, CTX_PIN_TOP, L"Pin to Top");
            AppendMenuW(menu, MF_STRING, CTX_PIN_BOT, L"Pin to Bottom");
            AppendMenuW(menu, MF_STRING, CTX_PIN_NONE, L"Unpin (Scrollable)");
            CheckMenuRadioItem(menu, CTX_PIN_TOP, CTX_PIN_NONE, pin_cmd,
                               MF_BYCOMMAND);
            AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
            AppendMenuW(menu, MF_STRING, CTX_ADD_CMD, L"Add Command...");
            AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
            AppendMenuW(menu, MF_STRING, CTX_DELETE, L"Delete Separator");
        }
    } else {
        AppendMenuW(menu, MF_STRING, CTX_ADD_CMD, L"Add Command...");
        AppendMenuW(menu, MF_STRING, CTX_ADD_SEP, L"Add Separator");
        if (h->cmd_count > 0) {
            AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
            AppendMenuW(menu, MF_STRING, CTX_MANAGE, L"Manage Commands...");
        }
    }

    SetForegroundWindow(h->hwnd);
    UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                              pt.x, pt.y, 0, h->hwnd, NULL);
    PostMessageW(h->hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);

    switch (cmd) {
        case CTX_RUN:
            sc_push_event_with_data(SC_EVENT_UI_RUN_ADB_CMD,
                                    (void *) (uintptr_t) idx);
            break;
        case CTX_EDIT:
            sc_push_event_with_data(SC_EVENT_UI_EDIT_ADB_CMD,
                                    (void *) (uintptr_t) idx);
            break;
        case CTX_PIN_TOP:
            sc_push_event_with_data(SC_EVENT_UI_PIN_ADB_CMD,
                                    (void *) (uintptr_t) (((size_t) idx << 2) | SC_CMD_PIN_TOP));
            break;
        case CTX_PIN_BOT:
            sc_push_event_with_data(SC_EVENT_UI_PIN_ADB_CMD,
                                    (void *) (uintptr_t) (((size_t) idx << 2) | SC_CMD_PIN_BOTTOM));
            break;
        case CTX_PIN_NONE:
            sc_push_event_with_data(SC_EVENT_UI_PIN_ADB_CMD,
                                    (void *) (uintptr_t) (((size_t) idx << 2) | SC_CMD_PIN_NONE));
            break;
        case CTX_INS_SEP_BELOW:
            sc_push_event_with_data(SC_EVENT_UI_ADD_ADB_SEP,
                                    (void *) (uintptr_t) (((size_t) (idx + 1) << 2) | item_pin));
            break;
        case CTX_ADD_CMD:
            sc_push_event_with_data(SC_EVENT_UI_ADD_ADB_CMD,
                                    (void *) (uintptr_t) (idx >= 0 ? item_pin : default_pin));
            break;
        case CTX_ADD_SEP:
            sc_push_event_with_data(SC_EVENT_UI_ADD_ADB_SEP,
                                    (void *) (uintptr_t) ((h->cmd_count << 2) | default_pin));
            break;
        case CTX_MANAGE:
            sc_push_event_with_data(SC_EVENT_UI_MANAGE_ADB_CMDS,
                                    (void *) (intptr_t) 0);
            break;
        case CTX_DELETE:
            sc_push_event_with_data(SC_EVENT_UI_DELETE_ADB_CMD,
                                    (void *) (uintptr_t) idx);
            break;
        default:
            break;
    }
    focus_canvas(h);
}

static LRESULT CALLBACK
panel_mid_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    struct sc_win_host *h = (void *) GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!h) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    switch (msg) {
        case WM_COMMAND:
            if (HIWORD(wp) == BN_CLICKED) {
                if ((HWND) lp == h->add_hwnd || (HWND) lp == h->panel_empty_hwnd) {
                    sc_push_event(SC_EVENT_UI_ADD_ADB_CMD);
                    return 0;
                }
                UINT id = LOWORD(wp);
                if (id >= ID_CMD_BASE && id < ID_CMD_BASE + 1000) {
                    sc_push_event_with_data(SC_EVENT_UI_RUN_ADB_CMD,
                                            (void *) (uintptr_t) (id - ID_CMD_BASE));
                    focus_canvas(h);
                }
            }
            return 0;
        case WM_DRAWITEM:
            return draw_host_control(h, (void *) lp);
        case WM_CONTEXTMENU:
            show_panel_context_menu(h, (HWND) wp, lp, SC_CMD_PIN_NONE);
            return 0;
        case WM_VSCROLL: {
            SCROLLINFO si = {.cbSize = sizeof(si), .fMask = SIF_ALL};
            GetScrollInfo(hwnd, SB_VERT, &si);
            int pos = si.nPos;
            switch (LOWORD(wp)) {
                case SB_LINEUP: pos -= px(h, 24); break;
                case SB_LINEDOWN: pos += px(h, 24); break;
                case SB_PAGEUP: pos -= (int) si.nPage; break;
                case SB_PAGEDOWN: pos += (int) si.nPage; break;
                case SB_THUMBTRACK: pos = si.nTrackPos; break;
                default: break;
            }
            scroll_panel_to(h, pos);
            return 0;
        }
        case WM_MOUSEWHEEL: {
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            scroll_panel_to(h, h->panel_scroll_y - (delta / WHEEL_DELTA) * px(h, 36));
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            FillRect(dc, &rc, sc_fluent_brush(dc, h->theme.colors.background));
            EndPaint(hwnd, &ps);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK
panel_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    struct sc_win_host *h = (void *) GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!h) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    switch (msg) {
        case WM_COMMAND:
            if (HIWORD(wp) == BN_CLICKED) {
                if ((HWND) lp == h->add_hwnd || (HWND) lp == h->panel_empty_hwnd) {
                    sc_push_event(SC_EVENT_UI_ADD_ADB_CMD);
                    return 0;
                }
                UINT id = LOWORD(wp);
                if (id >= ID_CMD_BASE && id < ID_CMD_BASE + 1000) {
                    sc_push_event_with_data(SC_EVENT_UI_RUN_ADB_CMD,
                                            (void *) (uintptr_t) (id - ID_CMD_BASE));
                    focus_canvas(h);
                }
            }
            return 0;
        case WM_DRAWITEM:
            return draw_host_control(h, (void *) lp);
        case WM_CONTEXTMENU:
            show_panel_context_menu(h, (HWND) wp, lp, SC_CMD_PIN_NONE);
            return 0;
        case WM_MOUSEWHEEL: {
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            scroll_panel_to(h, h->panel_scroll_y - (delta / WHEEL_DELTA) * px(h, 36));
            return 0;
        }
        case WM_CTLCOLORSTATIC:
            SetBkMode((HDC) wp, TRANSPARENT);
            SetTextColor((HDC) wp, h->theme.colors.text);
            return (LRESULT) sc_fluent_brush((HDC) wp, h->theme.colors.background);
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            FillRect(dc, &rc, sc_fluent_brush(dc, h->theme.colors.background));
            SetDCBrushColor(dc, h->theme.colors.stroke);
            // Left divider
            RECT div_left = {0, 0, 1, rc.bottom};
            FillRect(dc, &div_left, GetStockObject(DC_BRUSH));
            // Top pinned divider
            if (h->panel_div_top_y > 0) {
                RECT div_top = {1, h->panel_div_top_y, rc.right, h->panel_div_top_y + 1};
                FillRect(dc, &div_top, GetStockObject(DC_BRUSH));
            }
            // Bottom pinned divider
            if (h->panel_div_bot_y > 0) {
                RECT div_bot = {1, h->panel_div_bot_y, rc.right, h->panel_div_bot_y + 1};
                FillRect(dc, &div_bot, GetStockObject(DC_BRUSH));
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void
tray_menu(struct sc_win_host *h) {
    HMENU menu = CreatePopupMenu(), devices = CreatePopupMenu();
    bool visible = IsWindowVisible(h->hwnd);
    AppendMenuW(menu, MF_STRING, MENU_VISIBLE,
                visible ? L"Hide to Tray" : L"Show Window");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    for (size_t i = 0; i < h->count; ++i) {
        wchar_t label[384];
        SendMessageW(h->combo_hwnd, CB_GETLBTEXT, i, (LPARAM) label);
        AppendMenuW(devices, MF_STRING, MENU_DEVICE + i, label);
    }
    if (h->count) {
        LRESULT sel = SendMessageW(h->combo_hwnd, CB_GETCURSEL, 0, 0);
        if (sel != CB_ERR && *h->target) {
            CheckMenuRadioItem(devices, 0, h->count - 1, sel, MF_BYPOSITION);
        }
    } else {
        AppendMenuW(devices, MF_GRAYED, 0, L"(No ADB devices)");
    }
    AppendMenuW(menu, MF_POPUP, (UINT_PTR) devices, L"Devices");
    AppendMenuW(menu, MF_STRING, MENU_RECONNECT, L"Reconnect");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    if (h->update_downloading) {
        AppendMenuW(menu, MF_STRING | MF_GRAYED, MENU_UPDATE,
                    L"Downloading update...");
    } else if (h->update_available && *h->update_version) {
        wchar_t label[64];
        wchar_t *wver = sc_str_to_wchars(h->update_version);
        if (wver) {
            swprintf(label, ARRAY_LEN(label), L"Update to v%ls...", wver);
            free(wver);
        } else {
            wcscpy(label, L"Install Update...");
        }
        AppendMenuW(menu, MF_STRING, MENU_UPDATE, label);
    } else {
        AppendMenuW(menu, MF_STRING, MENU_UPDATE, L"Check for Updates...");
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, MENU_EXIT, L"Exit");
    POINT p;
    GetCursorPos(&p);
    SetForegroundWindow(h->hwnd);
    UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                              p.x, p.y, 0, h->hwnd, NULL);
    PostMessageW(h->hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
    switch (cmd) {
        case 0:
            break;
        case MENU_VISIBLE:
            sc_push_event(visible ? SC_EVENT_UI_HIDE_TO_TRAY
                                  : SC_EVENT_UI_SHOW_FROM_TRAY);
            break;
        case MENU_RECONNECT:
            sc_push_event(SC_EVENT_UI_SHOW_FROM_TRAY);
            sc_push_event(SC_EVENT_UI_RECONNECT);
            break;
        case MENU_UPDATE:
            sc_push_event(h->update_available ? SC_EVENT_UI_INSTALL_UPDATE
                                              : SC_EVENT_UI_CHECK_UPDATES);
            break;
        case MENU_EXIT:
            sc_push_event(SC_EVENT_UI_EXIT);
            break;
        default:
            select_device(h, cmd - MENU_DEVICE);
            break;
    }
}

static LRESULT CALLBACK
host_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    struct sc_win_host *h = (void *) GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!h) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    if (msg == h->activate) {
        sc_push_event(SC_EVENT_UI_SHOW_FROM_TRAY);
        return 0;
    }
    if (msg == h->shutdown_msg) {
        sc_push_event(SC_EVENT_UI_EXIT);
        return 0;
    }
    if (msg == h->taskbar) {
        Shell_NotifyIconW(NIM_ADD, &h->tray);
        return 0;
    }
    switch (msg) {
        case TRAY_CALLBACK:
            if (lp == WM_LBUTTONUP || lp == WM_LBUTTONDBLCLK) {
                sc_push_event(SC_EVENT_UI_SHOW_FROM_TRAY);
            } else if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) {
                tray_menu(h);
            }
            return 0;
        case WM_CLOSE:
            sc_push_event(SC_EVENT_UI_HIDE_TO_TRAY);
            return 0;
        case WM_SETFOCUS:
            focus_canvas(h);
            return 0;
        case WM_ACTIVATE:
            if (LOWORD(wp) != WA_INACTIVE) {
                focus_canvas(h);
            }
            break;
        case WM_GETMINMAXINFO:
            if (!h->fullscreen) {
                MINMAXINFO *info = (void *) lp;
                info->ptMinTrackSize = (POINT) {
                    px(h, 260) + active_panel_width(h),
                    px(h, 180) + active_statusbar_height(h),
                };
            }
            return 0;
        case WM_SIZING:
            if (!h->fullscreen && h->lock_aspect && h->content_w && h->content_h) {
                RECT *r = (void *) lp;
                RECT outer, client;
                GetWindowRect(hwnd, &outer);
                GetClientRect(hwnd, &client);
                int dx = outer.right - outer.left - client.right
                       + active_panel_width(h);
                int dy = outer.bottom - outer.top - client.bottom
                       + px(h, BAR_HEIGHT_DIP) + active_statusbar_height(h);
                if (wp == WMSZ_TOP || wp == WMSZ_BOTTOM) {
                    r->right = r->left + dx + MulDiv(r->bottom - r->top - dy,
                                                      h->content_w, h->content_h);
                } else {
                    int height = dy + MulDiv(r->right - r->left - dx,
                                             h->content_h, h->content_w);
                    if (wp == WMSZ_TOPLEFT || wp == WMSZ_TOPRIGHT) {
                        r->top = r->bottom - height;
                    } else {
                        r->bottom = r->top + height;
                    }
                }
                return TRUE;
            }
            break;
        case WM_SETTINGCHANGE:
        case WM_SYSCOLORCHANGE:
        case WM_THEMECHANGED:
            h->theme.colors = sc_fluent_colors();
            sc_fluent_apply_frame(hwnd, &h->theme.colors);
            theme_scrollbars(h->panel_mid_hwnd, &h->theme.colors);
            RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN);
            sc_push_event(SC_EVENT_UI_APPEARANCE_CHANGED);
            break;
        case WM_EXITSIZEMOVE:
            sc_push_event(SC_EVENT_UI_SETTINGS_CHANGED);
            return 0;
        case WM_DPICHANGED: {
            RECT *r = (void *) lp;
            set_dpi(h, HIWORD(wp));
            sc_push_event(SC_EVENT_UI_APPEARANCE_CHANGED);
            SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left,
                         r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_SIZE:
            layout(h);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void
sc_win_host_fullscreen(void *userdata, bool fullscreen) {
    struct sc_win_host *h = userdata;
    if (h->fullscreen == fullscreen) {
        return;
    }
    h->fullscreen = fullscreen;
    if (fullscreen) {
        GetWindowRect(h->hwnd, &h->saved_rect);
        h->saved_style = GetWindowLongPtrW(h->hwnd, GWL_STYLE);
    }
    RECT r = fullscreen ? monitor_rect(h->hwnd, true) : h->saved_rect;
    LONG_PTR style = fullscreen ? h->saved_style & ~WS_OVERLAPPEDWINDOW
                                : h->saved_style;
    if (!IsWindowVisible(h->hwnd)) {
        style &= ~WS_VISIBLE;
    }
    ShowWindow(h->bar_hwnd, fullscreen ? SW_HIDE : SW_SHOW);
    if (h->statusbar_hwnd) {
        ShowWindow(h->statusbar_hwnd, fullscreen ? SW_HIDE : SW_SHOW);
    }
    SetWindowLongPtrW(h->hwnd, GWL_STYLE, style);
    SetWindowPos(h->hwnd, NULL, r.left, r.top, r.right - r.left,
                 r.bottom - r.top, SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE);
    layout(h);
}

void
sc_win_host_set_aspect(void *userdata, int width, int height) {
    struct sc_win_host *h = userdata;
    h->content_w = width;
    h->content_h = height;
}

void
sc_win_host_resize(void *userdata, int width, int height) {
    struct sc_win_host *h = userdata;
    h->content_w = width;
    h->content_h = height;
    if (h->fullscreen || IsZoomed(h->hwnd) || IsIconic(h->hwnd)
            || width <= 0 || height <= 0) {
        return;
    }
    RECT work = monitor_rect(h->hwnd, false), outer, inner;
    GetWindowRect(h->hwnd, &outer);
    GetClientRect(h->hwnd, &inner);
    int dx = outer.right - outer.left - inner.right + active_panel_width(h);
    int dy = outer.bottom - outer.top - inner.bottom
           + px(h, BAR_HEIGHT_DIP) + active_statusbar_height(h);
    int maxw = work.right - work.left - dx;
    int maxh = work.bottom - work.top - dy;
    double scale = MIN(1., MIN((double) maxw / width, (double) maxh / height));
    int w = (int) (width * scale + .5) + dx;
    int ht = (int) (height * scale + .5) + dy;
    int x = CLAMP((outer.left + outer.right - w) / 2, work.left, work.right - w);
    int y = CLAMP((outer.top + outer.bottom - ht) / 2, work.top, work.bottom - ht);
    if (h->initial_x != SC_WINDOW_POSITION_UNDEFINED) {
        x = h->initial_x;
        h->initial_x = SC_WINDOW_POSITION_UNDEFINED;
    }
    if (h->initial_y != SC_WINDOW_POSITION_UNDEFINED) {
        y = h->initial_y;
        h->initial_y = SC_WINDOW_POSITION_UNDEFINED;
    }
    SetWindowPos(h->hwnd, NULL, x, y, w, ht, SWP_NOZORDER | SWP_NOACTIVATE);
}

void
sc_win_host_title(void *userdata, const char *title) {
    struct sc_win_host *h = userdata;
    wchar_t *wide = sc_str_to_wchars(title);
    if (wide) {
        SetWindowTextW(h->hwnd, wide);
        free(wide);
    }
}

static void
clear_cmd_buttons(struct sc_win_host *h) {
    for (size_t i = 0; i < h->cmd_count; ++i) {
        if (h->cmd_items[i].hwnd) {
            DestroyWindow(h->cmd_items[i].hwnd);
        }
    }
    free(h->cmd_items);
    h->cmd_items = NULL;
    h->cmd_count = 0;
}

void
sc_win_host_set_commands(struct sc_win_host *h,
                         const struct sc_custom_adb_cmd_list *cmds) {
    if (!h || !h->panel_hwnd || !h->panel_mid_hwnd) {
        return;
    }
    clear_cmd_buttons(h);
    size_t count = cmds ? cmds->count : 0;
    if (count > 1000) {
        count = 1000;
    }
    if (count > 0) {
        HINSTANCE inst = GetModuleHandleW(NULL);
        struct cmd_ui_item *items = calloc(count, sizeof(*items));
        if (items) {
            size_t created = 0;
            for (size_t i = 0; i < count; ++i) {
                const struct sc_custom_adb_cmd *c = &cmds->items[i];
                HWND parent = (c->pin == SC_CMD_PIN_NONE)
                            ? h->panel_mid_hwnd : h->panel_hwnd;
                HWND ctrl = NULL;
                if (c->kind == SC_CMD_KIND_SEPARATOR) {
                    ctrl = CreateWindowExW(
                        0, SEP_CLASS, NULL,
                        WS_CHILD | WS_VISIBLE | SS_NOTIFY,
                        0, 0, 1, 1, parent, NULL, inst, NULL);
                    if (ctrl) {
                        SetWindowLongPtrW(ctrl, GWLP_USERDATA, (LONG_PTR) h);
                    }
                } else {
                    wchar_t *wname = sc_str_to_wchars(c->name);
                    ctrl = CreateWindowExW(
                        0, WC_BUTTON, wname ? wname : L"Command",
                        WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                        0, 0, 1, 1, parent,
                        (HMENU) (INT_PTR) (ID_CMD_BASE + created), inst, NULL);
                    free(wname);
                    if (ctrl) {
                        track_control(ctrl, NULL);
                    }
                }
                if (ctrl) {
                    items[created].hwnd = ctrl;
                    items[created].kind = c->kind;
                    items[created].pin = c->pin;
                    ++created;
                }
            }
            h->cmd_items = items;
            h->cmd_count = created;
        }
    }
    layout_panel_contents(h);
}

struct cmd_dlg_state {
    struct sc_custom_adb_cmd_list *cmds;
    HWND list_hwnd, name_hwnd, text_hwnd, pin_hwnd;
    HWND btn_up, btn_down, btn_add, btn_save, btn_del, btn_run;
    struct sc_fluent_theme theme;
    HWND lbl_list, lbl_name, lbl_pin, lbl_cmd, hint;
    bool modified;
    bool done;
    int run_index;
};

static char *
lf_to_crlf(const char *src) {
    if (!src) {
        return strdup("");
    }
    size_t len = strlen(src);
    char *out = malloc(len * 2 + 1);
    if (!out) {
        return NULL;
    }
    size_t n = 0;
    for (size_t i = 0; i < len; ++i) {
        if (src[i] == '\n' && (i == 0 || src[i - 1] != '\r')) {
            out[n++] = '\r';
        }
        out[n++] = src[i];
    }
    out[n] = '\0';
    return out;
}

static char *
get_edit_utf8(HWND hwnd) {
    int len = GetWindowTextLengthW(hwnd);
    wchar_t *wide = malloc(((size_t) len + 1) * sizeof(*wide));
    if (!wide) {
        return NULL;
    }
    GetWindowTextW(hwnd, wide, len + 1);
    char *utf8 = sc_str_from_wchars(wide);
    free(wide);
    return utf8;
}

static void
set_edit_utf8(HWND hwnd, const char *text, bool multiline) {
    char *converted = multiline ? lf_to_crlf(text) : NULL;
    const char *use = converted ? converted : (text ? text : "");
    wchar_t *wide = sc_str_to_wchars(use);
    free(converted);
    if (wide) {
        SetWindowTextW(hwnd, wide);
        free(wide);
    } else {
        SetWindowTextW(hwnd, L"");
    }
}

static void
dlg_sync_buttons(struct cmd_dlg_state *st) {
    LRESULT sel = SendMessageW(st->list_hwnd, LB_GETCURSEL, 0, 0);
    bool has_sel = sel != LB_ERR && (size_t) sel < st->cmds->count;
    bool is_cmd = has_sel
               && st->cmds->items[sel].kind == SC_CMD_KIND_COMMAND;
    EnableWindow(st->btn_up, has_sel && sel > 0);
    EnableWindow(st->btn_down,
                 has_sel && (size_t) sel + 1 < st->cmds->count);
    EnableWindow(st->btn_save, is_cmd);
    InvalidateRect(st->btn_add, NULL, FALSE);
    EnableWindow(st->btn_del, has_sel);
    EnableWindow(st->btn_run, is_cmd);
    EnableWindow(st->name_hwnd, !has_sel || is_cmd);
    EnableWindow(st->text_hwnd, !has_sel || is_cmd);
}

static enum sc_cmd_pin
dlg_selected_pin(struct cmd_dlg_state *st) {
    LRESULT p = SendMessageW(st->pin_hwnd, CB_GETCURSEL, 0, 0);
    if (p == 1) {
        return SC_CMD_PIN_TOP;
    }
    if (p == 2) {
        return SC_CMD_PIN_BOTTOM;
    }
    return SC_CMD_PIN_NONE;
}

static int
pin_to_combo_idx(enum sc_cmd_pin pin) {
    if (pin == SC_CMD_PIN_TOP) {
        return 1;
    }
    if (pin == SC_CMD_PIN_BOTTOM) {
        return 2;
    }
    return 0;
}

static void
dlg_reload_list(struct cmd_dlg_state *st, int select_idx) {
    SendMessageW(st->list_hwnd, LB_RESETCONTENT, 0, 0);
    for (size_t i = 0; i < st->cmds->count; ++i) {
        const struct sc_custom_adb_cmd *it = &st->cmds->items[i];
        const wchar_t *prefix = (it->pin == SC_CMD_PIN_TOP) ? L"[Top] "
                              : (it->pin == SC_CMD_PIN_BOTTOM) ? L"[Bot] "
                              : L"";
        wchar_t label[256];
        if (it->kind == SC_CMD_KIND_SEPARATOR) {
            swprintf(label, ARRAY_LEN(label), L"%ls--- Separator ---", prefix);
        } else {
            wchar_t *wname = sc_str_to_wchars(it->name);
            swprintf(label, ARRAY_LEN(label), L"%ls%ls",
                     prefix, wname ? wname : L"Command");
            free(wname);
        }
        SendMessageW(st->list_hwnd, LB_ADDSTRING, 0, (LPARAM) label);
    }
    if (select_idx >= 0 && (size_t) select_idx < st->cmds->count) {
        const struct sc_custom_adb_cmd *it = &st->cmds->items[select_idx];
        SendMessageW(st->list_hwnd, LB_SETCURSEL, select_idx, 0);
        SendMessageW(st->pin_hwnd, CB_SETCURSEL, pin_to_combo_idx(it->pin), 0);
        if (it->kind == SC_CMD_KIND_SEPARATOR) {
            set_edit_utf8(st->name_hwnd, "", false);
            set_edit_utf8(st->text_hwnd, "", true);
        } else {
            set_edit_utf8(st->name_hwnd, it->name, false);
            set_edit_utf8(st->text_hwnd, it->command, true);
        }
    } else {
        SendMessageW(st->pin_hwnd, CB_SETCURSEL, 0, 0);
        set_edit_utf8(st->name_hwnd, "", false);
        set_edit_utf8(st->text_hwnd, "", true);
    }
    dlg_sync_buttons(st);
}

static bool
dlg_validate_inputs(HWND dlg, const char *name, const char *cmd) {
    if (!name || !*name) {
        MessageBoxW(dlg, L"Please enter a command name.",
                    L"Commands", MB_OK | MB_ICONWARNING);
        return false;
    }
    if (!cmd) {
        return false;
    }
    const char *p = cmd;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        ++p;
    }
    if (!*p) {
        MessageBoxW(dlg,
                    L"Please enter at least one shell command line.\n"
                    L"Example:\nadb shell input keyevent 26",
                    L"Commands", MB_OK | MB_ICONWARNING);
        return false;
    }
    return true;
}

static void
dlg_layout(HWND dlg, struct cmd_dlg_state *st, UINT dpi) {
    struct sc_fluent_theme old = st->theme;
    sc_fluent_set_dpi(&st->theme, dpi);
    for (HWND child = GetWindow(dlg, GW_CHILD); child;
            child = GetWindow(child, GW_HWNDNEXT)) {
        HFONT font = child == st->text_hwnd ? st->theme.mono
                   : child == st->lbl_list ? st->theme.heading
                   : child == st->hint ? st->theme.caption : st->theme.body;
        SendMessageW(child, WM_SETFONT, (WPARAM) font, FALSE);
    }
    sc_fluent_destroy_fonts(&old);
    size_combo(st->pin_hwnd, dpi);
    SendMessageW(st->list_hwnd, LB_SETITEMHEIGHT, 0, MulDiv(32, dpi, 96));

    RECT cr;
    GetClientRect(dlg, &cr);
    bool compact = cr.bottom < MulDiv(420, dpi, 96);
    int pad = MulDiv(compact ? 10 : 20, dpi, 96);
    int gap = MulDiv(compact ? 6 : 8, dpi, 96);
    int btn = MulDiv(32, dpi, 96);
    int label = MulDiv(24, dpi, 96);
    int right = cr.right - pad;
    int side = MulDiv(112, dpi, 96);
    int list_w = right - side - gap - pad;
    int list_y = pad + label + gap;
    int list_h = btn * (cr.bottom < MulDiv(480, dpi, 96) ? 3 : 4);
    MoveWindow(st->lbl_list, pad, pad, list_w, label, TRUE);
    MoveWindow(st->list_hwnd, pad, list_y, list_w, list_h, TRUE);
    HWND tools[] = {st->btn_up, st->btn_down, GetDlgItem(dlg, IDC_CMD_BTN_SEP)};
    for (int i = 0; i < 3; ++i) {
        int tool_h = list_h == 3 * btn ? btn - gap / 2 : btn;
        MoveWindow(tools[i], right - side, list_y + i * (list_h - tool_h) / 2,
                   side, tool_h, TRUE);
    }
    int y = list_y + list_h + pad;
    int pin_w = MulDiv(156, dpi, 96);
    int name_w = right - pin_w - 2 * gap - pad;
    MoveWindow(st->lbl_name, pad, y, name_w, label, TRUE);
    MoveWindow(st->lbl_pin, right - pin_w, y, pin_w, label, TRUE);
    y += label + gap / 2;
    int edit_pad = MulDiv(6, dpi, 96);
    MoveWindow(st->name_hwnd, pad, y + edit_pad, name_w, btn - edit_pad * 2, TRUE);
    MoveWindow(st->pin_hwnd, right - pin_w, y, pin_w, btn * 5, TRUE);
    y += btn + gap * 2;
    MoveWindow(st->lbl_cmd, pad, y, right - pad, label, TRUE);
    y += label + gap;
    int btn_y = cr.bottom - pad - btn;
    ShowWindow(st->hint, compact ? SW_HIDE : SW_SHOW);
    int hint_y = compact ? btn_y - gap : btn_y - label - gap * 2;
    MoveWindow(st->text_hwnd, pad, y, right - pad, MAX(1, hint_y - gap - y), TRUE);
    MoveWindow(st->hint, pad, hint_y, right - pad, label, TRUE);
    int bw = MIN(MulDiv(86, dpi, 96), (right - pad - 4 * gap) / 5);
    HWND actions[] = {st->btn_add, st->btn_save,
                      st->btn_del, st->btn_run};
    for (int i = 0; i < 4; ++i) {
        MoveWindow(actions[i], pad + i * (bw + gap), btn_y, bw, btn, TRUE);
    }
    MoveWindow(GetDlgItem(dlg, IDC_CMD_BTN_CLOSE), right - bw, btn_y, bw, btn, TRUE);
    RedrawWindow(dlg, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

static void
dlg_paint(HWND hwnd, struct cmd_dlg_state *st) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    const struct sc_fluent_colors *c = &st->theme.colors;
    RECT rc;
    GetClientRect(hwnd, &rc);
    FillRect(dc, &rc, sc_fluent_brush(dc, c->background));
    HWND fields[] = {st->list_hwnd, st->name_hwnd, st->text_hwnd};
    int r = MulDiv(5, st->theme.dpi, 96);
    for (size_t i = 0; i < ARRAY_LEN(fields); ++i) {
        HWND field = fields[i];
        GetWindowRect(field, &rc);
        MapWindowPoints(NULL, hwnd, (POINT *) &rc, 2);
        InflateRect(&rc, r, field == st->name_hwnd ? MulDiv(6, st->theme.dpi, 96) : r);
        sc_fluent_round_rect(dc, rc, r, c->surface,
                            field == GetFocus() ? c->accent : c->stroke);
    }
    EndPaint(hwnd, &ps);
}

static LRESULT CALLBACK
cmd_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    struct cmd_dlg_state *st = (void *) GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!st) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    const struct sc_fluent_colors *c = &st->theme.colors;
    switch (msg) {
        case WM_SETTINGCHANGE:
        case WM_SYSCOLORCHANGE:
        case WM_THEMECHANGED:
            st->theme.colors = sc_fluent_colors();
            sc_fluent_apply_frame(hwnd, c);
            theme_scrollbars(st->text_hwnd, c);
            theme_scrollbars(st->list_hwnd, c);
            RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN);
            break;
        case WM_DPICHANGED: {
            RECT *r = (RECT *) lp;
            SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left,
                         r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            dlg_layout(hwnd, st, HIWORD(wp));
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            dlg_paint(hwnd, st);
            return 0;
        case WM_CTLCOLORSTATIC:
            if ((HWND) lp != st->name_hwnd && (HWND) lp != st->text_hwnd) {
                SetBkColor((HDC) wp, c->background);
                SetTextColor((HDC) wp, (HWND) lp == st->hint ? c->secondary : c->text);
                return (LRESULT) sc_fluent_brush((HDC) wp, c->background);
            }
            // Disabled edits use WM_CTLCOLORSTATIC.
            // fall through
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX:
            SetBkColor((HDC) wp, c->surface);
            SetTextColor((HDC) wp, c->text);
            return (LRESULT) sc_fluent_brush((HDC) wp, c->surface);
        case WM_DRAWITEM: {
            DRAWITEMSTRUCT *di = (void *) lp;
            if (di->CtlType == ODT_BUTTON) {
                bool primary = di->hwndItem == st->btn_save
                            || (di->CtlID == IDC_CMD_BTN_ADD
                                && !IsWindowEnabled(st->btn_save));
                draw_button(&st->theme, di, NULL, false, primary, false);
            } else {
                draw_list_item(&st->theme, di);
            }
            return TRUE;
        }
        case WM_COMMAND: {
            UINT id = LOWORD(wp);
            UINT code = HIWORD(wp);
            if (code == EN_SETFOCUS || code == EN_KILLFOCUS
                    || (id == IDC_CMD_LIST && (code == LBN_SETFOCUS
                                             || code == LBN_KILLFOCUS))) {
                InvalidateRect(hwnd, NULL, FALSE);
            }
            if (id == IDC_CMD_LIST && code == LBN_SELCHANGE) {
                LRESULT sel = SendMessageW(st->list_hwnd, LB_GETCURSEL, 0, 0);
                if (sel != LB_ERR && (size_t) sel < st->cmds->count) {
                    const struct sc_custom_adb_cmd *it = &st->cmds->items[sel];
                    SendMessageW(st->pin_hwnd, CB_SETCURSEL,
                                 pin_to_combo_idx(it->pin), 0);
                    if (it->kind == SC_CMD_KIND_SEPARATOR) {
                        set_edit_utf8(st->name_hwnd, "", false);
                        set_edit_utf8(st->text_hwnd, "", true);
                    } else {
                        set_edit_utf8(st->name_hwnd, it->name, false);
                        set_edit_utf8(st->text_hwnd, it->command, true);
                    }
                }
                dlg_sync_buttons(st);
                return 0;
            }
            if (id == IDC_CMD_PIN && code == CBN_SELCHANGE) {
                LRESULT sel = SendMessageW(st->list_hwnd, LB_GETCURSEL, 0, 0);
                if (sel != LB_ERR && (size_t) sel < st->cmds->count) {
                    enum sc_cmd_pin pin = dlg_selected_pin(st);
                    if (st->cmds->items[sel].pin != pin
                            && sc_adb_cmds_set_pin(st->cmds, (size_t) sel, pin)) {
                        st->modified = true;
                        dlg_reload_list(st, (int) sel);
                    }
                }
                return 0;
            }
            if (id == IDC_CMD_BTN_UP && code == BN_CLICKED) {
                LRESULT sel = SendMessageW(st->list_hwnd, LB_GETCURSEL, 0, 0);
                if (sel != LB_ERR && sel > 0
                        && (size_t) sel < st->cmds->count) {
                    if (sc_adb_cmds_move(st->cmds, (size_t) sel,
                                         (size_t) sel - 1)) {
                        st->modified = true;
                        dlg_reload_list(st, (int) sel - 1);
                    }
                }
                return 0;
            }
            if (id == IDC_CMD_BTN_DOWN && code == BN_CLICKED) {
                LRESULT sel = SendMessageW(st->list_hwnd, LB_GETCURSEL, 0, 0);
                if (sel != LB_ERR && (size_t) sel + 1 < st->cmds->count) {
                    if (sc_adb_cmds_move(st->cmds, (size_t) sel,
                                         (size_t) sel + 1)) {
                        st->modified = true;
                        dlg_reload_list(st, (int) sel + 1);
                    }
                }
                return 0;
            }
            if (id == IDC_CMD_BTN_SEP && code == BN_CLICKED) {
                LRESULT sel = SendMessageW(st->list_hwnd, LB_GETCURSEL, 0, 0);
                size_t insert_at = (sel != LB_ERR && (size_t) sel < st->cmds->count)
                                 ? (size_t) sel + 1 : st->cmds->count;
                enum sc_cmd_pin pin = dlg_selected_pin(st);
                if (sc_adb_cmds_insert_separator(st->cmds, insert_at, pin)) {
                    st->modified = true;
                    dlg_reload_list(st, (int) insert_at);
                }
                return 0;
            }
            if (id == IDC_CMD_BTN_ADD && code == BN_CLICKED) {
                char *name = get_edit_utf8(st->name_hwnd);
                char *cmd = get_edit_utf8(st->text_hwnd);
                enum sc_cmd_pin pin = dlg_selected_pin(st);
                if (dlg_validate_inputs(hwnd, name, cmd)) {
                    if (sc_adb_cmds_add_ex(st->cmds, name, cmd, pin)) {
                        st->modified = true;
                        dlg_reload_list(st, (int) st->cmds->count - 1);
                    }
                }
                free(name);
                free(cmd);
                return 0;
            }
            if (id == IDC_CMD_BTN_SAVE && code == BN_CLICKED) {
                LRESULT sel = SendMessageW(st->list_hwnd, LB_GETCURSEL, 0, 0);
                if (sel != LB_ERR && (size_t) sel < st->cmds->count
                        && st->cmds->items[sel].kind == SC_CMD_KIND_COMMAND) {
                    char *name = get_edit_utf8(st->name_hwnd);
                    char *cmd = get_edit_utf8(st->text_hwnd);
                    enum sc_cmd_pin pin = dlg_selected_pin(st);
                    if (dlg_validate_inputs(hwnd, name, cmd)) {
                        if (sc_adb_cmds_update(st->cmds, (size_t) sel, name, cmd)) {
                            sc_adb_cmds_set_pin(st->cmds, (size_t) sel, pin);
                            st->modified = true;
                            dlg_reload_list(st, (int) sel);
                        }
                    }
                    free(name);
                    free(cmd);
                }
                return 0;
            }
            if (id == IDC_CMD_BTN_DELETE && code == BN_CLICKED) {
                LRESULT sel = SendMessageW(st->list_hwnd, LB_GETCURSEL, 0, 0);
                if (sel != LB_ERR && (size_t) sel < st->cmds->count) {
                    if (sc_adb_cmds_remove(st->cmds, (size_t) sel)) {
                        st->modified = true;
                        int next = (int) sel;
                        if (next >= (int) st->cmds->count) {
                            next = (int) st->cmds->count - 1;
                        }
                        dlg_reload_list(st, next);
                    }
                }
                return 0;
            }
            if (id == IDC_CMD_BTN_RUN && code == BN_CLICKED) {
                LRESULT sel = SendMessageW(st->list_hwnd, LB_GETCURSEL, 0, 0);
                if (sel != LB_ERR && (size_t) sel < st->cmds->count
                        && st->cmds->items[sel].kind == SC_CMD_KIND_COMMAND) {
                    st->run_index = (int) sel;
                    st->done = true;
                }
                return 0;
            }
            if (id == IDC_CMD_BTN_CLOSE && code == BN_CLICKED) {
                st->done = true;
                return 0;
            }
            break;
        }
        case WM_CLOSE:
            st->done = true;
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool
sc_win_host_manage_commands_dialog(struct sc_win_host *h,
                                   struct sc_custom_adb_cmd_list *cmds,
                                   int initial_select_index,
                                   int *out_run_index) {
    if (out_run_index) {
        *out_run_index = -1;
    }
    if (!h || !cmds) {
        return false;
    }
    HINSTANCE inst = GetModuleHandleW(NULL);
    WNDCLASSEXW wc = {
        .cbSize = sizeof(wc),
        .style = CS_HREDRAW | CS_VREDRAW,
        .lpfnWndProc = cmd_dlg_proc,
        .hInstance = inst,
        .hCursor = LoadCursorW(NULL, IDC_ARROW),
        .lpszClassName = CMD_DIALOG_CLASS,
    };
    RegisterClassExW(&wc);

    RECT work = monitor_rect(h->hwnd, false);
    int dw = MIN(px(h, 572), work.right - work.left);
    int dh = MIN(px(h, 550), work.bottom - work.top);
    RECT owner_rc;
    GetWindowRect(h->hwnd, &owner_rc);
    int x = owner_rc.left + ((owner_rc.right - owner_rc.left) - dw) / 2;
    int y = owner_rc.top + ((owner_rc.bottom - owner_rc.top) - dh) / 2;
    x = CLAMP(x, work.left, MAX(work.left, work.right - dw));
    y = CLAMP(y, work.top, MAX(work.top, work.bottom - dh));

    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME, CMD_DIALOG_CLASS, L"Manage Shell Commands",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
        x, y, dw, dh, h->hwnd, NULL, inst, NULL);
    if (!dlg) {
        return false;
    }

    struct cmd_dlg_state st = {
        .cmds = cmds,
        .run_index = -1,
    };
    SetWindowLongPtrW(dlg, GWLP_USERDATA, (LONG_PTR) &st);

    st.theme.colors = h->theme.colors;
    sc_fluent_apply_frame(dlg, &st.theme.colors);
    DWORD child = WS_CHILD | WS_VISIBLE;
    DWORD input = child | WS_TABSTOP;
    st.lbl_list = CreateWindowExW(0, WC_STATIC, L"Saved commands", child,
        0, 0, 1, 1, dlg, NULL, inst, NULL);
    st.list_hwnd = CreateWindowExW(0, WC_LISTBOX, NULL,
        input | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | LBS_HASSTRINGS
              | LBS_OWNERDRAWFIXED | WS_VSCROLL,
        0, 0, 1, 1, dlg, (HMENU) (INT_PTR) IDC_CMD_LIST, inst, NULL);

    st.lbl_name = CreateWindowExW(0, WC_STATIC, L"Name", child,
        0, 0, 1, 1, dlg, NULL, inst, NULL);
    st.lbl_pin = CreateWindowExW(0, WC_STATIC, L"Position", child,
        0, 0, 1, 1, dlg, NULL, inst, NULL);
    st.name_hwnd = CreateWindowExW(0, WC_EDIT, NULL, input | ES_AUTOHSCROLL,
        0, 0, 1, 1, dlg, (HMENU) (INT_PTR) IDC_CMD_NAME, inst, NULL);
    st.pin_hwnd = CreateWindowExW(0, WC_COMBOBOX, NULL,
        input | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS,
        0, 0, 1, 1, dlg, (HMENU) (INT_PTR) IDC_CMD_PIN, inst, NULL);
    track_control(st.pin_hwnd, &st.theme);
    SendMessageW(st.pin_hwnd, CB_ADDSTRING, 0, (LPARAM) L"Scrollable");
    SendMessageW(st.pin_hwnd, CB_ADDSTRING, 0, (LPARAM) L"Pin to top");
    SendMessageW(st.pin_hwnd, CB_ADDSTRING, 0, (LPARAM) L"Pin to bottom");

    st.lbl_cmd = CreateWindowExW(0, WC_STATIC, L"Shell command", child,
        0, 0, 1, 1, dlg, NULL, inst, NULL);
    st.text_hwnd = CreateWindowExW(0, WC_EDIT, NULL,
        input | ES_MULTILINE | ES_AUTOVSCROLL | ES_AUTOHSCROLL
              | ES_WANTRETURN | WS_VSCROLL | WS_HSCROLL,
        0, 0, 1, 1, dlg, (HMENU) (INT_PTR) IDC_CMD_TEXT, inst, NULL);
    st.hint = CreateWindowExW(0, WC_STATIC,
        L"Use adb directly. %ANDROID_SERIAL% refers to the active device.",
        child, 0, 0, 1, 1, dlg, NULL, inst, NULL);

    const struct {
        int id;
        const wchar_t *text;
    } buttons[] = {
        {IDC_CMD_BTN_UP, L"Move up"}, {IDC_CMD_BTN_DOWN, L"Move down"},
        {IDC_CMD_BTN_SEP, L"Add separator"}, {IDC_CMD_BTN_ADD, L"Add"},
        {IDC_CMD_BTN_SAVE, L"Save"}, {IDC_CMD_BTN_DELETE, L"Delete"},
        {IDC_CMD_BTN_RUN, L"Run"}, {IDC_CMD_BTN_CLOSE, L"Close"},
    };
    for (size_t i = 0; i < ARRAY_LEN(buttons); ++i) {
        HWND btn = CreateWindowExW(0, WC_BUTTON, buttons[i].text, input | BS_OWNERDRAW,
            0, 0, 1, 1, dlg, (HMENU) (INT_PTR) buttons[i].id, inst, NULL);
        track_control(btn, NULL);
    }
    st.btn_up = GetDlgItem(dlg, IDC_CMD_BTN_UP);
    st.btn_down = GetDlgItem(dlg, IDC_CMD_BTN_DOWN);
    st.btn_add = GetDlgItem(dlg, IDC_CMD_BTN_ADD);
    st.btn_save = GetDlgItem(dlg, IDC_CMD_BTN_SAVE);
    st.btn_del = GetDlgItem(dlg, IDC_CMD_BTN_DELETE);
    st.btn_run = GetDlgItem(dlg, IDC_CMD_BTN_RUN);
    theme_scrollbars(st.text_hwnd, &st.theme.colors);
    theme_scrollbars(st.list_hwnd, &st.theme.colors);
    dlg_layout(dlg, &st, sc_fluent_dpi(dlg));

    int init_sel = (initial_select_index >= 0
                    && (size_t) initial_select_index < cmds->count)
                 ? initial_select_index : -1;
    dlg_reload_list(&st, init_sel);
    EnableWindow(h->hwnd, FALSE);
    ShowWindow(dlg, SW_SHOW);
    if (init_sel < 0 || cmds->items[init_sel].kind == SC_CMD_KIND_COMMAND) {
        SetFocus(st.name_hwnd);
    }

    MSG msg;
    while (!st.done && GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
            st.done = true;
            break;
        }
        bool in_multiline_return =
            (msg.message == WM_KEYDOWN || msg.message == WM_CHAR)
            && msg.wParam == VK_RETURN
            && GetFocus() == st.text_hwnd;
        if (in_multiline_return || !IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    EnableWindow(h->hwnd, TRUE);
    SetForegroundWindow(h->hwnd);
    DestroyWindow(dlg);
    sc_fluent_destroy_fonts(&st.theme);
    focus_canvas(h);

    if (out_run_index) {
        *out_run_index = st.run_index;
    }
    return st.modified;
}

void
sc_win_host_set_update_state(struct sc_win_host *h, bool available,
                             bool downloading, const char *version) {
    h->update_available = available;
    h->update_downloading = downloading;
    if (version && *version) {
        snprintf(h->update_version, sizeof(h->update_version), "%s", version);
    } else if (!available) {
        h->update_version[0] = '\0';
    }
}

void
sc_win_host_notify(struct sc_win_host *h, const char *title, const char *body) {
    if (!h || !h->tray.hWnd || !title || !body) {
        return;
    }
    wchar_t *wtitle = sc_str_to_wchars(title);
    wchar_t *wbody = sc_str_to_wchars(body);
    if (wtitle && wbody) {
        UINT orig_flags = h->tray.uFlags;
        h->tray.uFlags |= NIF_INFO;
        h->tray.dwInfoFlags = NIIF_INFO;
        wcsncpy(h->tray.szInfoTitle, wtitle, ARRAY_LEN(h->tray.szInfoTitle) - 1);
        h->tray.szInfoTitle[ARRAY_LEN(h->tray.szInfoTitle) - 1] = L'\0';
        wcsncpy(h->tray.szInfo, wbody, ARRAY_LEN(h->tray.szInfo) - 1);
        h->tray.szInfo[ARRAY_LEN(h->tray.szInfo) - 1] = L'\0';
        Shell_NotifyIconW(NIM_MODIFY, &h->tray);
        h->tray.uFlags = orig_flags;
        h->tray.szInfoTitle[0] = L'\0';
        h->tray.szInfo[0] = L'\0';
    }
    free(wtitle);
    free(wbody);
}

void
sc_win_host_visible(struct sc_win_host *h, bool visible) {
    ShowWindow(h->hwnd, !visible ? SW_HIDE : IsIconic(h->hwnd) ? SW_RESTORE : SW_SHOW);
    if (visible) {
        SetForegroundWindow(h->hwnd);
        focus_canvas(h);
    }
}

static void
add_item(struct sc_win_host *h, const char *serial, const char *model,
         const char *state, bool wifi) {
    char label[384];
    snprintf(label, sizeof(label), "%s%s%s%s%s%s%s%s",
             model, *model ? " (" : "", serial, *model ? ")" : "",
             state ? " [" : "", state ? state : "", state ? "]" : "",
             wifi ? " [Wi-Fi]" : "");
    wchar_t *wide = sc_str_to_wchars(label);
    if (wide) {
        LRESULT index = SendMessageW(h->combo_hwnd, CB_ADDSTRING, 0, (LPARAM) wide);
        if (index >= 0) {
            strcpy(h->serials[h->count++], serial);
        }
        free(wide);
    }
}

void
sc_win_host_update(struct sc_win_host *h, const struct sc_adb_device_list *list,
                   const struct sc_reconnect_fsm *fsm) {
    if (strcmp(h->target, fsm->target_serial)) {
        strcpy(h->target, fsm->target_serial);
        h->model[0] = 0;
    }
    void *items = realloc(h->serials, (list->count + 1) * sizeof(*h->serials));
    if (!items) {
        return;
    }
    h->serials = items;
    h->count = 0;
    SendMessageW(h->combo_hwnd, WM_SETREDRAW, FALSE, 0);
    SendMessageW(h->combo_hwnd, CB_RESETCONTENT, 0, 0);
    if (*h->target && !fsm->online) {
        add_item(h, h->target, h->model, "Waiting", strchr(h->target, ':') != NULL);
    }
    for (size_t i = 0; i < list->count; ++i) {
        const struct sc_adb_entry *d = &list->items[i];
        if (!strcmp(h->target, d->serial) && *d->model) {
            strcpy(h->model, d->model);
        }
        add_item(h, d->serial, d->model,
                 sc_adb_state_online(d->state) ? NULL : d->state, d->is_tcpip);
    }
    if (!h->count) {
        SendMessageW(h->combo_hwnd, CB_ADDSTRING, 0, (LPARAM) L"No devices");
    }
    size_t sel = 0;
    while (sel < h->count && strcmp(h->target, h->serials[sel])) {
        ++sel;
    }
    SendMessageW(h->combo_hwnd, CB_SETCURSEL, sel < h->count ? sel : 0, 0);
    SendMessageW(h->combo_hwnd, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(h->combo_hwnd, NULL, TRUE);

    bool connected = fsm->state == SC_FSM_STREAMING;
    bool connecting = fsm->state == SC_FSM_CONNECTING;
    h->connection = fsm->state;
    InvalidateRect(h->statusbar_hwnd, NULL, FALSE);
    const char *name = connected && *h->model ? h->model : h->target;
    wchar_t *wide = sc_str_to_wchars(name);
    if ((connected || connecting) && wide) {
        swprintf(h->tray.szTip, ARRAY_LEN(h->tray.szTip),
                 L"jj-scrcpy \u2014 %ls (%.90ls)",
                 connected ? L"Connected" : L"Connecting", wide);
    } else {
        wcscpy(h->tray.szTip, L"jj-scrcpy \u2014 Waiting");
    }
    free(wide);
    Shell_NotifyIconW(NIM_MODIFY, &h->tray);
}

struct sc_win_host *
sc_win_host_create(const struct scrcpy_options *options,
                   const struct sc_ui_settings *settings) {
    INITCOMMONCONTROLSEX controls = {sizeof(controls), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&controls);
    struct sc_win_host *h = calloc(1, sizeof(*h));
    if (!h) {
        return NULL;
    }
    if (settings) {
        h->panel_expanded = settings->panel_expanded;
    }
    HINSTANCE instance = GetModuleHandleW(NULL);
    HICON icon = LoadIconW(instance, MAKEINTRESOURCEW(0));
    if (!icon) {
        icon = LoadIconW(NULL, IDI_APPLICATION);
    }
    WNDCLASSEXW wc = {
        .cbSize = sizeof(wc), .lpfnWndProc = host_proc,
        .hInstance = instance, .hIcon = icon,
        .hCursor = LoadCursorW(NULL, IDC_ARROW), .lpszClassName = SC_HOST_CLASS,
    };
    RegisterClassExW(&wc);
    wc.lpfnWndProc = bar_proc;
    wc.lpszClassName = BAR_CLASS;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = panel_proc;
    wc.lpszClassName = PANEL_CLASS;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = panel_mid_proc;
    wc.lpszClassName = PANEL_MID_CLASS;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = sep_proc;
    wc.lpszClassName = SEP_CLASS;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = statusbar_proc;
    wc.lpszClassName = STATUSBAR_CLASS;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = DefWindowProcW;
    wc.lpszClassName = CANVAS_CLASS;
    wc.style = CS_OWNDC;
    RegisterClassExW(&wc);

    h->activate = RegisterWindowMessageW(SC_ACTIVATE_MESSAGE);
    h->shutdown_msg = RegisterWindowMessageW(SC_SHUTDOWN_MESSAGE);
    h->taskbar = RegisterWindowMessageW(L"TaskbarCreated");
    h->initial_x = options->window_x;
    h->initial_y = options->window_y;
    h->lock_aspect = options->window_aspect_ratio_lock;
    DWORD style = options->window_borderless ? WS_POPUP : WS_OVERLAPPEDWINDOW;
    h->hwnd = CreateWindowExW(options->always_on_top ? WS_EX_TOPMOST : 0,
        SC_HOST_CLASS, L"jj-scrcpy", style | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 420, 820, NULL, NULL, instance, NULL);
    if (!h->hwnd || !h->activate || !h->shutdown_msg || !h->taskbar) {
        goto fail;
    }
    if (!sc_fluent_init(&h->gdiplus)) {
        goto fail;
    }
    h->theme.colors = sc_fluent_colors();
    sc_fluent_apply_frame(h->hwnd, &h->theme.colors);
    h->theme.dpi = sc_fluent_dpi(h->hwnd);
    RECT work = monitor_rect(h->hwnd, false);
    int max_w = MAX(1, work.right - work.left);
    int max_h = MAX(1, work.bottom - work.top);
    int min_w = px(h, 260) + active_panel_width(h);
    int min_h = px(h, 180) + active_statusbar_height(h);
    bool has_cli_size = options->window_width > 0
                     || options->window_height > 0;
    int w, ht;
    if (!has_cli_size && settings && settings->has_window_size) {
        w = CLAMP(settings->window_w, MIN(min_w, max_w), max_w);
        ht = CLAMP(settings->window_h, MIN(min_h, max_h), max_h);
    } else {
        int base_w = 420 + (h->panel_expanded ? PANEL_WIDTH_DIP : 0);
        w = MIN(px(h, base_w), max_w);
        ht = MIN(px(h, 820), max_h);
    }
    MoveWindow(h->hwnd, (work.left + work.right - w) / 2,
               (work.top + work.bottom - ht) / 2, w, ht, FALSE);

    DWORD child = WS_VISIBLE | WS_CHILD;
    DWORD pane = child | WS_CLIPSIBLINGS | WS_CLIPCHILDREN;
    h->bar_hwnd = CreateWindowExW(0, BAR_CLASS, NULL, pane, 0, 0, 1, 1,
                                  h->hwnd, NULL, instance, NULL);
    h->canvas_hwnd = CreateWindowExW(0, CANVAS_CLASS, NULL, pane, 0, 0, 1, 1,
                                     h->hwnd, NULL, instance, NULL);
    h->panel_hwnd = CreateWindowExW(0, PANEL_CLASS, NULL,
                                    WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
                                    0, 0, 1, 1, h->hwnd, NULL, instance, NULL);
    h->panel_mid_hwnd = CreateWindowExW(0, PANEL_MID_CLASS, NULL,
                                        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS
                                        | WS_CLIPCHILDREN | WS_VSCROLL,
                                        0, 0, 1, 1, h->panel_hwnd, NULL, instance, NULL);
    h->statusbar_hwnd = CreateWindowExW(0, STATUSBAR_CLASS, NULL, pane,
                                        0, 0, 1, 1, h->hwnd, NULL, instance, NULL);
    h->combo_hwnd = CreateWindowExW(0, WC_COMBOBOX, NULL,
        child | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL | WS_TABSTOP,
        0, 0, 1, 1, h->bar_hwnd, NULL, instance, NULL);
    h->refresh_hwnd = CreateWindowExW(0, WC_BUTTON, L"Reconnect",
        child | BS_OWNERDRAW, 0, 0, 1, 1, h->bar_hwnd, NULL, instance, NULL);
    h->toggle_hwnd = CreateWindowExW(0, WC_BUTTON,
        h->panel_expanded ? L"Hide commands" : L"Show commands",
        child | BS_OWNERDRAW, 0, 0, 1, 1, h->bar_hwnd, NULL, instance, NULL);
    h->add_hwnd = CreateWindowExW(0, WC_BUTTON, L"Add command",
        child | BS_OWNERDRAW, 0, 0, 1, 1, h->panel_hwnd, NULL, instance, NULL);
    h->panel_title_hwnd = CreateWindowExW(0, WC_STATIC, L"Commands",
        child | SS_LEFT | SS_CENTERIMAGE | SS_NOTIFY,
        0, 0, 1, 1, h->panel_hwnd, NULL, instance, NULL);
    h->panel_empty_hwnd = CreateWindowExW(0, WC_BUTTON, L"Add command",
        child | BS_OWNERDRAW, 0, 0, 1, 1, h->panel_mid_hwnd, NULL, instance, NULL);

    if (!h->bar_hwnd || !h->canvas_hwnd || !h->panel_hwnd
            || !h->panel_mid_hwnd || !h->statusbar_hwnd
            || !h->combo_hwnd || !h->add_hwnd
            || !h->refresh_hwnd || !h->toggle_hwnd
            || !h->panel_title_hwnd || !h->panel_empty_hwnd) {
        goto fail;
    }
    SetWindowLongPtrW(h->hwnd, GWLP_USERDATA, (LONG_PTR) h);
    SetWindowLongPtrW(h->bar_hwnd, GWLP_USERDATA, (LONG_PTR) h);
    SetWindowLongPtrW(h->panel_hwnd, GWLP_USERDATA, (LONG_PTR) h);
    SetWindowLongPtrW(h->panel_mid_hwnd, GWLP_USERDATA, (LONG_PTR) h);
    SetWindowLongPtrW(h->statusbar_hwnd, GWLP_USERDATA, (LONG_PTR) h);
    theme_scrollbars(h->panel_mid_hwnd, &h->theme.colors);
    track_control(h->combo_hwnd, &h->theme);
    track_control(h->refresh_hwnd, NULL);
    track_control(h->toggle_hwnd, NULL);
    track_control(h->add_hwnd, NULL);
    track_control(h->panel_empty_hwnd, NULL);
    set_dpi(h, h->theme.dpi);
    h->tooltip_hwnd = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASS, NULL,
        WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT, CW_USEDEFAULT,
        CW_USEDEFAULT, CW_USEDEFAULT, h->hwnd, NULL, instance, NULL);
    add_tooltip(h, h->refresh_hwnd, L"Refresh and reconnect");
    add_tooltip(h, h->toggle_hwnd, L"Toggle command panel");
    add_tooltip(h, h->add_hwnd, L"Add command");
    h->tray = (NOTIFYICONDATAW) {
        .cbSize = sizeof(h->tray), .hWnd = h->hwnd, .uID = 1,
        .uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP,
        .uCallbackMessage = TRAY_CALLBACK, .hIcon = icon,
        .szTip = L"jj-scrcpy \u2014 Waiting",
    };
    if (!Shell_NotifyIconW(NIM_ADD, &h->tray)) {
        LOGW("Could not add notification icon, waiting for TaskbarCreated");
    }
    return h;

fail:
    sc_win_host_destroy(h);
    return NULL;
}

void
sc_win_host_destroy(struct sc_win_host *h) {
    if (h->tray.hWnd) {
        Shell_NotifyIconW(NIM_DELETE, &h->tray);
    }
    clear_cmd_buttons(h);
    if (h->hwnd) {
        DestroyWindow(h->hwnd);
    }
    sc_fluent_destroy_fonts(&h->theme);
    sc_fluent_shutdown(h->gdiplus);
    free(h->serials);
    free(h);
}
