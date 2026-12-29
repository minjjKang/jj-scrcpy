#define UNICODE
#define _UNICODE
#include "win_host.h"
#include "terminal.h"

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
#define SPLITTER_DIP 6
#define MIN_PANEL_DIP 160
#define MIN_TERMINAL_DIP 144
#define PANEL_HEADER_DIP 44
#define SEP_HEIGHT_DIP 12
#define GRIP_WIDTH_DIP 26

enum {
    MENU_VISIBLE = 1,
    MENU_NEW_WINDOW,
    MENU_RECONNECT,
    MENU_UPDATE,
    MENU_EXIT,
    MENU_DEVICE,
};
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
    CTX_DELETE,
};
enum {
    IDC_CMD_NAME = 3002,
    IDC_CMD_TEXT,
    IDC_CMD_BTN_SAVE,
    IDC_CMD_BTN_CLOSE,
    IDC_CMD_BTN_DEVICE,
};

struct cmd_ui_item {
    HWND hwnd;
    enum sc_cmd_kind kind;
    enum sc_cmd_pin pin;
    unsigned options;
    int top, bottom; // client coordinates of the containing panel
};

struct panel_drag {
    HWND source;
    size_t from;
    POINT start, cursor;
    bool dragging, can_run;
    HWND marker_parent;
    RECT marker;
    size_t slot;
    enum sc_cmd_pin pin;
};

struct tray_device_item {
    char serial[128];
    wchar_t label[384];
    bool active;
};

struct sc_win_tray {
    HWND hwnd;
    NOTIFYICONDATAW tray;
    UINT activate, shutdown_msg, taskbar;
    bool update_available;
    bool update_downloading;
    char update_version[32];
    size_t window_count;
    size_t visible_count;
    struct tray_device_item *devices;
    size_t device_count;
};

struct sc_win_host {
    struct sc_terminal *terminal;
    uint32_t id;
    HWND hwnd, bar_hwnd, canvas_hwnd, combo_hwnd, tooltip_hwnd;
    HWND minimize, maximize, close_btn;
    HWND refresh_hwnd, toggle_hwnd, statusbar_hwnd;
    HWND panel_hwnd, panel_mid_hwnd, panel_title_hwnd, panel_empty_hwnd, add_hwnd;
    struct cmd_ui_item *cmd_items;
    size_t cmd_count;
    struct panel_drag drag;
    bool panel_expanded, terminal_expanded;
    HWND root_toggle;
    bool auto_root;
    bool online, rooted;
    HWND terminal_toggle;
    int panel_width, terminal_height;
    RECT panel_edge, terminal_edge;
    enum { SPLIT_NONE, SPLIT_PANEL, SPLIT_TERMINAL } resizing;
    int drag_offset;
    int panel_scroll_y;
    int panel_mid_content_h;
    int panel_div_top_y;
    int panel_div_bot_y;
    wchar_t statusbar_text[256];
    bool statusbar_error;
    UINT activate, shutdown_msg;
    struct sc_fluent_theme theme;
    enum sc_fsm_state connection;
    bool borderless;
    bool fullscreen;
    bool lock_aspect;
    int content_w, content_h;
    int initial_x, initial_y;
    RECT saved_rect;
    LONG_PTR saved_style;
    char target[128], model[128];
    char (*serials)[128];
    size_t count;
};

static ULONG_PTR g_gdiplus_token;
static unsigned g_gdiplus_refs;
static bool g_classes_registered;

static bool
fluent_acquire(void) {
    if (g_gdiplus_refs == 0) {
        if (!sc_fluent_init(&g_gdiplus_token)) {
            return false;
        }
    }
    ++g_gdiplus_refs;
    return true;
}

static void
fluent_release(void) {
    if (g_gdiplus_refs > 0 && --g_gdiplus_refs == 0) {
        sc_fluent_shutdown(g_gdiplus_token);
        g_gdiplus_token = 0;
    }
}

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
    out->terminal_collapsed = !h->terminal_expanded;
    out->panel_width_dip = h->panel_width;
    out->terminal_height_dip = h->terminal_height;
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
    return (h->panel_expanded && !h->fullscreen) ? px(h, h->panel_width) : 0;
}

struct sc_terminal *
sc_win_host_terminal(struct sc_win_host *h) {
    return h->terminal;
}

static int
terminal_height(struct sc_win_host *h) {
    return h->fullscreen || !h->terminal_expanded ? 0 : px(h, h->terminal_height);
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
place_panel_item(struct cmd_ui_item *item, int x, int y, int w, int height) {
    item->top = y;
    item->bottom = y + height;
    MoveWindow(item->hwnd, x, y, w, height, TRUE);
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

    bool compact = pw < px(h, 180);
    int button = px(h, compact ? 26 : 30);
    int button_y = (header - button) / 2;
    int right = pw - (compact ? pad_v : pad);
    int root_x = right - button;
    if (h->cmd_count) {
        root_x -= button + px(h, 2);
    }
    int title_w = MAX(1, root_x - outer_x);
    MoveWindow(h->panel_title_hwnd, outer_x, 0, title_w, header, TRUE);
    MoveWindow(h->root_toggle, root_x, button_y, button, button, TRUE);
    ShowWindow(h->add_hwnd, h->cmd_count ? SW_SHOW : SW_HIDE);
    MoveWindow(h->add_hwnd, right - button, button_y, button, button, TRUE);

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
            place_panel_item(&h->cmd_items[i], outer_x, y, outer_w, ih);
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
            place_panel_item(&h->cmd_items[i], outer_x, y, outer_w, ih);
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
            place_panel_item(&h->cmd_items[i], pad, y, inner_w, ih);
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
    int panel_w = MIN(active_panel_width(h), MAX(0, w - px(h, 120)));
    if (bar) {
        bool compact = w < px(h, 500);
        int pad = px(h, compact ? 6 : 12);
        int gap = px(h, compact ? 2 : 6);
        int button = px(h, w < px(h, 360) ? 26 : 32);
        int y = (bar - button) / 2;
        int right = w;
        MoveWindow(h->bar_hwnd, 0, 0, w, bar, TRUE);
        if (!h->borderless) {
            int cap = px(h, compact ? 32 : 46);
            int top = IsZoomed(h->hwnd) ? 0 : px(h, 5);
            right -= 3 * cap;
            MoveWindow(h->minimize, right, top, cap, bar - top - 1, TRUE);
            MoveWindow(h->maximize, right + cap, top, cap, bar - top - 1, TRUE);
            MoveWindow(h->close_btn, right + 2 * cap, top, cap, bar - top - 1, TRUE);
        }
        int toggle_x = right - pad - button;
        int terminal_x = toggle_x - button - gap;
        // Reserve a drag target between device actions and panel switches.
        int group = MIN(terminal_x - px(h, compact ? 24 : 40),
                        pad + px(h, 320) + button + gap);
        int refresh_x = group - button;
        int combo = MAX(1, refresh_x - gap - pad);
        MoveWindow(h->combo_hwnd, pad, y, combo, px(h, 300), TRUE);
        MoveWindow(h->refresh_hwnd, refresh_x, y, button, button, TRUE);
        MoveWindow(h->terminal_toggle, terminal_x, y, button, button, TRUE);
        MoveWindow(h->toggle_hwnd, toggle_x, y, button, button, TRUE);
        InvalidateRect(h->bar_hwnd, NULL, FALSE);
    }
    int term_h = MIN(terminal_height(h),
                     MAX(0, rc.bottom - bar - sb_h - px(h, 70)));
    int edge = px(h, SPLITTER_DIP);
    int body_h = MAX(1, rc.bottom - bar - sb_h - term_h);
    h->terminal_edge = (RECT) {0, bar + body_h, w,
                               bar + body_h + MIN(edge, term_h)};
    sc_terminal_layout(h->terminal, bar + body_h + edge, w, MAX(0, term_h - edge));
    int canvas_w = MAX(1, w - panel_w);
    h->panel_edge = (RECT) {canvas_w, bar, canvas_w + MIN(edge, panel_w),
                            bar + body_h};
    InvalidateRect(h->hwnd, NULL, FALSE);
    MoveWindow(h->canvas_hwnd, 0, bar, canvas_w, body_h, TRUE);
    if (panel_w > 0) {
        ShowWindow(h->panel_hwnd, SW_SHOW);
        MoveWindow(h->panel_hwnd, canvas_w + edge, bar,
                   MAX(1, panel_w - edge), body_h, TRUE);
        layout_panel_contents(h);
    } else {
        ShowWindow(h->panel_hwnd, SW_HIDE);
    }
    if (h->statusbar_hwnd) {
        if (sb_h > 0) {
            ShowWindow(h->statusbar_hwnd, SW_SHOW);
            MoveWindow(h->statusbar_hwnd, 0, bar + body_h + term_h, w, sb_h, TRUE);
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
    SendMessageW(h->combo_hwnd, CB_SETDROPPEDWIDTH, px(h, 360), 0);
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
toggle_panel(struct sc_win_host *h, bool terminal) {
    bool expand;
    if (terminal) {
        expand = h->terminal_expanded = !h->terminal_expanded;
        SetWindowTextW(h->terminal_toggle, expand ? L"Hide terminal" : L"Show terminal");
        InvalidateRect(h->terminal_toggle, NULL, FALSE);
    } else {
        expand = h->panel_expanded = !h->panel_expanded;
        SetWindowTextW(h->toggle_hwnd, expand ? L"Hide commands" : L"Show commands");
        InvalidateRect(h->toggle_hwnd, NULL, FALSE);
    }

    if (!h->fullscreen && !IsZoomed(h->hwnd) && !IsIconic(h->hwnd)) {
        RECT r;
        GetWindowRect(h->hwnd, &r);
        RECT work = monitor_rect(h->hwnd, false);
        int delta = px(h, terminal ? h->terminal_height : h->panel_width);
        int w = r.right - r.left;
        int height = r.bottom - r.top;
        if (terminal) {
            height += expand ? delta : -delta;
        } else {
            w += expand ? delta : -delta;
        }
        w = MIN(MAX(px(h, 300), w), work.right - work.left);
        height = MIN(MAX(px(h, 212), height), work.bottom - work.top);
        int x = CLAMP(r.left, work.left, work.right - w);
        int y = CLAMP(r.top, work.top, work.bottom - height);
        SetWindowPos(h->hwnd, NULL, x, y, w, height,
                     SWP_NOZORDER | SWP_NOACTIVATE);
    }
    layout(h);
    focus_canvas(h);
    sc_push_window_event(SC_EVENT_UI_SETTINGS_CHANGED, h->id);
}

static void
select_device(struct sc_win_host *h, size_t index) {
    if (index < h->count) {
        char *serial = strdup(h->serials[index]);
        if (serial && !sc_push_window_event_with_data(
                SC_EVENT_UI_SELECT_DEVICE, h->id, serial)) {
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
    if (!GetDlgCtrlID(hwnd) && rc.right < MulDiv(115, t->dpi, 96)) {
        sc_fluent_text(dc, t->icon, c->text, rc, L"\ue8ea", DT_CENTER);
        return;
    }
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
    if (!GetDlgCtrlID(hwnd) && label[0] == L'\0') {
        sc_fluent_text(dc, t->body, c->secondary, rc, L"Select a device", DT_LEFT);
    } else {
        sc_fluent_text(dc, t->body, c->text, rc, label, DT_LEFT);
    }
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
    LRESULT n = SendMessageW(di->hwndItem, CB_GETLBTEXTLEN, di->itemID, 0);
    if (n >= 0 && (size_t) n < ARRAY_LEN(label)) {
        SendMessageW(di->hwndItem, CB_GETLBTEXT, di->itemID, (LPARAM) label);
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
        // Six-dot grip. The whole row can be dragged.
        int dot = MulDiv(2, t->dpi, 96);
        int step = MulDiv(4, t->dpi, 96);
        int x = rc.right - MulDiv(17, t->dpi, 96);
        int y = (rc.top + rc.bottom - dot) / 2;
        HBRUSH brush = sc_fluent_brush(dc, c->disabled);
        for (int i = -1; i <= 1; ++i) {
            RECT grip = {x, y + i * step, x + dot, y + i * step + dot};
            FillRect(dc, &grip, brush);
            OffsetRect(&grip, step, 0);
            FillRect(dc, &grip, brush);
        }
        rc.right -= MulDiv(GRIP_WIDTH_DIP, t->dpi, 96);
    }
    sc_fluent_text(dc, t->body, fg, rc, label, command ? DT_LEFT : DT_CENTER);
}

static LRESULT
draw_host_control(struct sc_win_host *h, const DRAWITEMSTRUCT *di) {
    if (di->CtlType == ODT_COMBOBOX) {
        draw_list_item(&h->theme, di);
    } else {
        HWND btn = di->hwndItem;
        if (btn == h->minimize || btn == h->maximize || btn == h->close_btn) {
            const struct sc_fluent_colors *c = &h->theme.colors;
            bool down = di->itemState & ODS_SELECTED;
            bool hot = is_hot(btn) || down;
            bool close_hot = hot && btn == h->close_btn && !c->high_contrast;
            COLORREF bg = close_hot ? (down ? RGB(180, 20, 30) : RGB(196, 43, 28))
                        : down ? c->pressed : hot ? c->hover : c->background;
            const wchar_t *glyph = btn == h->minimize ? L"\ue921"
                                 : btn == h->close_btn ? L"\ue8bb"
                                 : IsZoomed(h->hwnd) ? L"\ue923" : L"\ue922";
            FillRect(di->hDC, &di->rcItem, sc_fluent_brush(di->hDC, bg));
            RECT icon = di->rcItem;
            if (!IsZoomed(h->hwnd)) {
                icon.bottom -= px(h, 5);
            }
            sc_fluent_text(di->hDC, h->theme.small_icon,
                           close_hot ? RGB(255, 255, 255) : c->text,
                           icon, glyph, DT_CENTER);
            return TRUE;
        }
        const wchar_t *glyph = btn == h->refresh_hwnd ? L"\ue72c"
                             : btn == h->root_toggle ? L"\ue72e"
                             : btn == h->terminal_toggle ? L"\ue756"
                             : btn == h->toggle_hwnd ? L"\ue8a0"
                             : btn == h->add_hwnd ? L"\ue710" : NULL;
        bool active = (btn == h->root_toggle && h->auto_root)
                   || (btn == h->toggle_hwnd && h->panel_expanded)
                   || (btn == h->terminal_toggle && h->terminal_expanded);
        draw_button(&h->theme, di, glyph, active, false, di->CtlID >= ID_CMD_BASE);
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
        case WM_NCHITTEST:
            return h->borderless ? HTCLIENT : HTTRANSPARENT;
        case WM_COMMAND:
            if (lp && ((HWND) lp == h->minimize || (HWND) lp == h->maximize
                    || (HWND) lp == h->close_btn)) {
                if (HIWORD(wp) == BN_CLICKED) {
                    UINT cmd = (HWND) lp == h->minimize ? SC_MINIMIZE
                             : (HWND) lp == h->close_btn ? SC_CLOSE
                             : IsZoomed(h->hwnd) ? SC_RESTORE : SC_MAXIMIZE;
                    PostMessageW(h->hwnd, WM_SYSCOMMAND, cmd, 0);
                }
            } else if ((HWND) lp == h->combo_hwnd) {
                if (HIWORD(wp) == CBN_SELENDOK) {
                    select_device(h, SendMessageW(h->combo_hwnd, CB_GETCURSEL, 0, 0));
                    SetFocus(h->canvas_hwnd);
                } else if (HIWORD(wp) == CBN_CLOSEUP) {
                    SetFocus(h->canvas_hwnd);
                }
            } else if ((HWND) lp == h->refresh_hwnd && HIWORD(wp) == BN_CLICKED) {
                sc_push_window_event(SC_EVENT_UI_RECONNECT, h->id);
                focus_canvas(h);
            } else if ((HWND) lp == h->toggle_hwnd && HIWORD(wp) == BN_CLICKED) {
                toggle_panel(h, false);
            } else if ((HWND) lp == h->terminal_toggle && HIWORD(wp) == BN_CLICKED) {
                toggle_panel(h, true);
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
            if (h->minimize) {
                RECT cap;
                GetWindowRect(h->minimize, &cap);
                MapWindowPoints(NULL, hwnd, (POINT *) &cap, 2);
                RECT divider = {cap.left - 1, px(h, 16), cap.left,
                                rc.bottom - px(h, 16)};
                FillRect(dc, &divider, sc_fluent_brush(dc, h->theme.colors.stroke));
            }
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

#define DRAG_SCROLL_TIMER 1

static void
set_drop_marker(struct sc_win_host *h, HWND parent, RECT rect) {
    struct panel_drag *d = &h->drag;
    if (d->marker_parent == parent && EqualRect(&d->marker, &rect)) {
        return;
    }
    if (d->marker_parent) {
        InvalidateRect(d->marker_parent, &d->marker, FALSE);
    }
    d->marker_parent = parent;
    d->marker = rect;
    if (parent) {
        InvalidateRect(parent, &rect, FALSE);
    }
}

static void
paint_drop_marker(struct sc_win_host *h, HWND hwnd, HDC dc) {
    if (h->drag.marker_parent == hwnd) {
        FillRect(dc, &h->drag.marker, sc_fluent_brush(dc, h->theme.colors.accent));
    }
}

static void
update_drop_target(struct sc_win_host *h, bool scroll) {
    struct panel_drag *d = &h->drag;
    RECT area;
    GetClientRect(h->panel_hwnd, &area);
    area.top = px(h, PANEL_HEADER_DIP);
    if (!PtInRect(&area, d->cursor)) {
        set_drop_marker(h, NULL, (RECT) {0});
        SetCursor(LoadCursorW(NULL, IDC_NO));
        return;
    }
    SetCursor(LoadCursorW(NULL, IDC_SIZEALL));

    // The pinned rows belong to the panel, the scrollable rows to its child.
    POINT pt = d->cursor;
    HWND parent = h->panel_hwnd;
    if (pt.y < h->panel_div_top_y) {
        d->pin = SC_CMD_PIN_TOP;
    } else if (h->panel_div_bot_y && pt.y >= h->panel_div_bot_y) {
        d->pin = SC_CMD_PIN_BOTTOM;
        area.top = h->panel_div_bot_y;
    } else {
        d->pin = SC_CMD_PIN_NONE;
        parent = h->panel_mid_hwnd;
        MapWindowPoints(h->panel_hwnd, parent, &pt, 1);
        GetClientRect(parent, &area);
        if (scroll) {
            int edge = MIN(px(h, 24), area.bottom / 3);
            int dy = pt.y < edge ? -1 : pt.y >= area.bottom - edge ? 1 : 0;
            if (dy) {
                scroll_panel_to(h, h->panel_scroll_y + dy * px(h, 12));
            }
        }
    }

    // Find the gap between rows in visual order. Store the corresponding
    // insertion slot in the unfiltered command list (before removing source).
    d->slot = h->cmd_count;
    int half_gap = px(h, 3);
    int gap = px(h, 6);
    int y = area.top + half_gap;
    for (size_t i = 0; i < h->cmd_count; ++i) {
        const struct cmd_ui_item *item = &h->cmd_items[i];
        if (item->pin != d->pin) {
            continue;
        }
        // Use a visible gap even if scrolling clips the first or last row.
        bool before = pt.y < (item->top + item->bottom) / 2;
        if (item->top >= area.top + gap
                && (before || item->bottom + gap > area.bottom)) {
            d->slot = i;
            y = item->top - half_gap;
            break;
        }
        d->slot = i + 1;
        y = item->bottom + half_gap;
    }
    int pad = px(h, 12), line = px(h, 2);
    RECT marker = {pad, y - line / 2, area.right - pad, y - line / 2 + line};
    set_drop_marker(h, parent, marker);
}

static void
cancel_panel_drag(struct sc_win_host *h) {
    if (!h->drag.source) {
        return;
    }
    KillTimer(h->panel_hwnd, DRAG_SCROLL_TIMER);
    set_drop_marker(h, NULL, (RECT) {0});
    SendMessageW(h->drag.source, BM_SETSTATE, FALSE, 0);
    h->drag = (struct panel_drag) {0};
    if (GetCapture() == h->panel_hwnd) {
        ReleaseCapture();
    }
}

static POINT
mouse_point(LPARAM lp) {
    return (POINT) {(short) LOWORD(lp), (short) HIWORD(lp)};
}

// Capture on the stationary panel so scrolling cannot move the pointer's
// coordinate system. Keep keyboard activation on the native button.
static LRESULT CALLBACK
command_item_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id,
                  DWORD_PTR data) {
    struct sc_win_host *h = (void *) data;
    if (id >= h->cmd_count) {
        return DefSubclassProc(hwnd, msg, wp, lp);
    }
    if (msg == WM_SETCURSOR && LOWORD(lp) == HTCLIENT) {
        POINT pt;
        RECT rc;
        GetCursorPos(&pt);
        GetWindowRect(hwnd, &rc);
        if (h->cmd_items[id].kind == SC_CMD_KIND_SEPARATOR
                || pt.x >= rc.right - px(h, GRIP_WIDTH_DIP)) {
            SetCursor(LoadCursorW(NULL, IDC_SIZEALL));
            return TRUE;
        }
    }
    if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK) {
        POINT pt = mouse_point(lp);
        RECT rc;
        GetClientRect(hwnd, &rc);
        // Clicking the grip alone should never run a shell command.
        bool can_run = h->cmd_items[id].kind == SC_CMD_KIND_COMMAND
                    && pt.x < rc.right - px(h, GRIP_WIDTH_DIP);
        MapWindowPoints(hwnd, h->panel_hwnd, &pt, 1);
        SetFocus(h->panel_hwnd);
        SetCapture(h->panel_hwnd);
        if (GetCapture() == h->panel_hwnd) {
            h->drag = (struct panel_drag) {
                .source = hwnd, .from = id, .start = pt, .cursor = pt,
                .can_run = can_run,
            };
            SendMessageW(hwnd, BM_SETSTATE, TRUE, 0);
        }
        return 0;
    }
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, command_item_proc, id);
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

static void
panel_pointer(struct sc_win_host *h, POINT pt, bool released) {
    struct panel_drag *d = &h->drag;
    d->cursor = pt;
    if (!d->dragging && (abs(pt.x - d->start.x) >= GetSystemMetrics(SM_CXDRAG)
                      || abs(pt.y - d->start.y) >= GetSystemMetrics(SM_CYDRAG))) {
        d->dragging = true;
        SetTimer(h->panel_hwnd, DRAG_SCROLL_TIMER, 60, NULL);
    }
    if (d->dragging) {
        update_drop_target(h, false);
    }
    if (!released) {
        return;
    }
    if (d->dragging) {
        if (d->marker_parent) {
            // Each panel holds at most 1000 rows. Pack the source and the
            // destination (slot plus two pin bits) in separate words.
            uintptr_t move = MAKELONG((d->slot << 2) | d->pin, d->from);
            sc_push_window_event_with_data(SC_EVENT_UI_MOVE_ADB_CMD, h->id,
                                           (void *) move);
        }
    } else if (d->can_run) {
        RECT rc;
        GetWindowRect(d->source, &rc);
        ClientToScreen(h->panel_hwnd, &pt);
        if (PtInRect(&rc, pt)) {
            sc_push_window_event_with_data(SC_EVENT_UI_RUN_ADB_CMD, h->id,
                                           (void *) d->from);
        }
    }
    cancel_panel_drag(h);
    focus_canvas(h);
}

struct popup_row {
    wchar_t text[384];
    const wchar_t *icon;
    bool separator;
    bool destructive;
};

struct popup_style {
    struct sc_fluent_theme theme;
    struct popup_row *rows;
    size_t count;
    HBRUSH background;
};

static const wchar_t *
popup_icon(UINT id, bool submenu, bool device) {
    if (device) {
        return L"\ue8ea"; // Phone
    }
    if (submenu) {
        return L"\ue772"; // Devices
    }
    switch (id) {
        case CTX_RUN: return L"\ue768";
        case CTX_EDIT: return L"\ue70f";
        case CTX_PIN_TOP: return L"\ue74a";
        case CTX_PIN_BOT: return L"\ue74b";
        case CTX_PIN_NONE: return L"\ue77a";
        case CTX_INS_SEP_BELOW:
        case CTX_ADD_SEP: return L"\ue738";
        case CTX_ADD_CMD: return L"\ue710";
        case CTX_DELETE: return L"\ue74d";
        case MENU_VISIBLE: return L"\ue7c4";
        case MENU_NEW_WINDOW: return L"\ue710";
        case MENU_RECONNECT: return L"\ue72c";
        case MENU_UPDATE: return L"\ue896";
        case MENU_EXIT: return L"\ue7e8";
        default: return L"";
    }
}

// Retain the native menu strings, command IDs, radio checks and submenus.
static void
style_popup(struct popup_style *style, HMENU menu, bool devices) {
    MENUINFO info = {
        .cbSize = sizeof(info), .fMask = MIM_BACKGROUND | MIM_STYLE,
        .hbrBack = style->background, .dwStyle = MNS_NOCHECK,
    };
    SetMenuInfo(menu, &info);
    int count = GetMenuItemCount(menu);
    for (int i = 0; i < count; ++i) {
        struct popup_row *row = &style->rows[style->count++];
        MENUITEMINFOW item = {
            .cbSize = sizeof(item),
            .fMask = MIIM_FTYPE | MIIM_ID | MIIM_STRING | MIIM_SUBMENU,
            .dwTypeData = row->text, .cch = ARRAY_LEN(row->text),
        };
        if (!GetMenuItemInfoW(menu, i, TRUE, &item)) {
            continue;
        }
        row->separator = item.fType & MFT_SEPARATOR;
        row->destructive = !devices && item.wID == CTX_DELETE;
        row->icon = popup_icon(item.wID, item.hSubMenu != NULL, devices);
        item.fMask = MIIM_FTYPE | MIIM_DATA;
        item.fType |= MFT_OWNERDRAW;
        item.dwItemData = style->count;
        SetMenuItemInfoW(menu, i, TRUE, &item);
    }
}

static void
measure_popup_row(const struct sc_fluent_theme *t, const struct popup_row *row,
                  MEASUREITEMSTRUCT *mi) {
    mi->itemHeight = MulDiv(row->separator ? 9 : 36, t->dpi, 96);
    mi->itemWidth = 0;
    if (!row->separator) {
        HDC dc = GetDC(NULL);
        HFONT old = SelectObject(dc, t->body);
        SIZE size = {0};
        GetTextExtentPoint32W(dc, row->text, (int) wcslen(row->text), &size);
        SelectObject(dc, old);
        ReleaseDC(NULL, dc);
        int width = size.cx + MulDiv(70, t->dpi, 96);
        mi->itemWidth = CLAMP(width, MulDiv(196, t->dpi, 96),
                             MulDiv(440, t->dpi, 96));
    }
}

static void
draw_popup_row(const struct sc_fluent_theme *t, const struct popup_row *row,
               const DRAWITEMSTRUCT *di) {
    const struct sc_fluent_colors *c = &t->colors;
    HDC dc = di->hDC;
    RECT rc = di->rcItem;
    FillRect(dc, &rc, sc_fluent_brush(dc, c->surface));
    if (row->separator) {
        InflateRect(&rc, -MulDiv(12, t->dpi, 96), 0);
        rc.top = (rc.top + rc.bottom) / 2;
        rc.bottom = rc.top + 1;
        FillRect(dc, &rc, sc_fluent_brush(dc, c->stroke));
        return;
    }

    bool disabled = di->itemState & (ODS_DISABLED | ODS_GRAYED);
    bool checked = di->itemState & ODS_CHECKED;
    bool selected = !disabled && (di->itemState & ODS_SELECTED);
    if (selected) {
        RECT highlight = rc;
        InflateRect(&highlight, -MulDiv(4, t->dpi, 96), -1);
        sc_fluent_round_rect(dc, highlight, MulDiv(5, t->dpi, 96),
                             c->hover, c->hover);
    }
    COLORREF fg = disabled ? c->disabled : row->destructive ? c->error : c->text;
    COLORREF icon = disabled ? c->disabled : checked ? c->accent
                  : row->destructive ? c->error : c->secondary;
    RECT glyph = rc;
    glyph.left += MulDiv(6, t->dpi, 96);
    glyph.right = rc.left + MulDiv(40, t->dpi, 96);
    sc_fluent_text(dc, t->icon, icon, glyph, checked ? L"\ue73e" : row->icon,
                   DT_CENTER);
    rc.left += MulDiv(44, t->dpi, 96);
    rc.right -= MulDiv(24, t->dpi, 96);
    sc_fluent_text(dc, t->body, fg, rc, row->text, DT_LEFT);
}

static LRESULT CALLBACK
popup_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id,
           DWORD_PTR data) {
    struct popup_style *style = (void *) data;
    if (!wp && msg == WM_MEASUREITEM) {
        MEASUREITEMSTRUCT *mi = (void *) lp;
        if (mi->CtlType == ODT_MENU && mi->itemData && mi->itemData <= style->count) {
            measure_popup_row(&style->theme, &style->rows[mi->itemData - 1], mi);
            return TRUE;
        }
    } else if (!wp && msg == WM_DRAWITEM) {
        DRAWITEMSTRUCT *di = (void *) lp;
        if (di->CtlType == ODT_MENU && di->itemData && di->itemData <= style->count) {
            draw_popup_row(&style->theme, &style->rows[di->itemData - 1], di);
            return TRUE;
        }
    }
    (void) id;
    return DefSubclassProc(hwnd, msg, wp, lp);
}

// The popup owns its resources for the duration of the modal tracking loop.
// The tray can be active even when there are no mirroring windows.
static UINT
track_popup(HWND owner, HMENU menu, HMENU devices, POINT pt) {
    struct popup_style style = {.theme.colors = sc_fluent_colors()};
    UINT_PTR id = (UINT_PTR) &style;
    int count = GetMenuItemCount(menu) + (devices ? GetMenuItemCount(devices) : 0);
    bool styled = false;
    bool acquired = count > 0 && !style.theme.colors.high_contrast
                 && fluent_acquire();
    if (acquired) {
        style.rows = calloc(count, sizeof(*style.rows));
        style.background = CreateSolidBrush(style.theme.colors.surface);
        sc_fluent_set_dpi(&style.theme, sc_fluent_dpi(owner));
        styled = style.rows && style.background
              && SetWindowSubclass(owner, popup_proc, id, (DWORD_PTR) &style);
        if (styled) {
            style_popup(&style, menu, false);
            if (devices) {
                style_popup(&style, devices, true);
            }
        }
    }
    SetForegroundWindow(owner);
    UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                              pt.x, pt.y, 0, owner, NULL);
    PostMessageW(owner, WM_NULL, 0, 0);
    DestroyMenu(menu);
    if (styled) {
        RemoveWindowSubclass(owner, popup_proc, id);
    }
    if (acquired) {
        sc_fluent_destroy_fonts(&style.theme);
        DeleteObject(style.background);
        free(style.rows);
        fluent_release();
    }
    return cmd;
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
        // Disabled buttons receive right-clicks through their parent.
        if (idx < 0 && target_hwnd) {
            POINT local = pt;
            ScreenToClient(target_hwnd, &local);
            idx = find_cmd_item_index(h, ChildWindowFromPoint(target_hwnd, local));
        }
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
            UINT state = IsWindowEnabled(h->cmd_items[idx].hwnd)
                       ? MF_ENABLED : MF_GRAYED;
            AppendMenuW(menu, MF_STRING | state, CTX_RUN, L"Run");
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
    }

    UINT cmd = track_popup(h->hwnd, menu, NULL, pt);
    switch (cmd) {
        case CTX_RUN:
            sc_push_window_event_with_data(SC_EVENT_UI_RUN_ADB_CMD, h->id,
                                           (void *) (uintptr_t) idx);
            break;
        case CTX_EDIT:
            sc_push_window_event_with_data(SC_EVENT_UI_EDIT_ADB_CMD, h->id,
                                           (void *) (uintptr_t) idx);
            break;
        case CTX_PIN_TOP:
            sc_push_window_event_with_data(
                SC_EVENT_UI_PIN_ADB_CMD, h->id,
                (void *) (uintptr_t) (((size_t) idx << 2) | SC_CMD_PIN_TOP));
            break;
        case CTX_PIN_BOT:
            sc_push_window_event_with_data(
                SC_EVENT_UI_PIN_ADB_CMD, h->id,
                (void *) (uintptr_t) (((size_t) idx << 2) | SC_CMD_PIN_BOTTOM));
            break;
        case CTX_PIN_NONE:
            sc_push_window_event_with_data(
                SC_EVENT_UI_PIN_ADB_CMD, h->id,
                (void *) (uintptr_t) (((size_t) idx << 2) | SC_CMD_PIN_NONE));
            break;
        case CTX_INS_SEP_BELOW:
            sc_push_window_event_with_data(
                SC_EVENT_UI_ADD_ADB_SEP, h->id,
                (void *) (uintptr_t) (((size_t) (idx + 1) << 2) | item_pin));
            break;
        case CTX_ADD_CMD:
            sc_push_window_event_with_data(
                SC_EVENT_UI_ADD_ADB_CMD, h->id,
                (void *) (uintptr_t) (idx >= 0 ? item_pin : default_pin));
            break;
        case CTX_ADD_SEP:
            sc_push_window_event_with_data(
                SC_EVENT_UI_ADD_ADB_SEP, h->id,
                (void *) (uintptr_t) ((h->cmd_count << 2) | default_pin));
            break;
        case CTX_DELETE:
            sc_push_window_event_with_data(SC_EVENT_UI_DELETE_ADB_CMD, h->id,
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
                    sc_push_window_event(SC_EVENT_UI_ADD_ADB_CMD, h->id);
                    return 0;
                }
                UINT id = LOWORD(wp);
                if (id >= ID_CMD_BASE && id < ID_CMD_BASE + 1000) {
                    sc_push_window_event_with_data(
                        SC_EVENT_UI_RUN_ADB_CMD, h->id,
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
            paint_drop_marker(h, hwnd, dc);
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
        case WM_MOUSEMOVE:
        case WM_LBUTTONUP:
            if (h->drag.source) {
                panel_pointer(h, mouse_point(lp), msg == WM_LBUTTONUP);
                return 0;
            }
            break;
        case WM_TIMER:
            if (wp == DRAG_SCROLL_TIMER && h->drag.dragging) {
                update_drop_target(h, true);
                return 0;
            }
            break;
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE && h->drag.source) {
                cancel_panel_drag(h);
                focus_canvas(h);
                return 0;
            }
            break;
        case WM_CANCELMODE:
        case WM_CAPTURECHANGED:
        case WM_KILLFOCUS:
            cancel_panel_drag(h);
            break;
        case WM_RBUTTONDOWN:
            if (h->drag.source) {
                cancel_panel_drag(h);
                return 0;
            }
            break;
        case WM_COMMAND:
            if (HIWORD(wp) == BN_CLICKED) {
                if ((HWND) lp == h->root_toggle) {
                    sc_push_window_event(SC_EVENT_UI_TOGGLE_AUTO_ROOT, h->id);
                    focus_canvas(h);
                    return 0;
                }
                if ((HWND) lp == h->add_hwnd || (HWND) lp == h->panel_empty_hwnd) {
                    sc_push_window_event(SC_EVENT_UI_ADD_ADB_CMD, h->id);
                    return 0;
                }
                UINT id = LOWORD(wp);
                if (id >= ID_CMD_BASE && id < ID_CMD_BASE + 1000) {
                    sc_push_window_event_with_data(
                        SC_EVENT_UI_RUN_ADB_CMD, h->id,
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
            paint_drop_marker(h, hwnd, dc);
            EndPaint(hwnd, &ps);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void
format_device_label(char *dst, size_t dst_size, const char *serial,
                    const char *model, const char *state, bool wifi) {
    snprintf(dst, dst_size, "%s%s%s%s%s%s%s%s",
             model, *model ? " (" : "", serial, *model ? ")" : "",
             state ? " [" : "", state ? state : "", state ? "]" : "",
             wifi ? " [Wi-Fi]" : "");
}

static void
tray_menu(struct sc_win_tray *t) {
    HMENU menu = CreatePopupMenu(), devices = CreatePopupMenu();
    if (!menu || !devices) {
        if (menu) {
            DestroyMenu(menu);
        }
        if (devices) {
            DestroyMenu(devices);
        }
        return;
    }
    bool any_visible = t->visible_count > 0;
    const wchar_t *vis_label;
    if (any_visible) {
        vis_label = t->window_count > 1 ? L"Hide All to Tray" : L"Hide to Tray";
    } else {
        vis_label = t->window_count > 1 ? L"Show All Windows" : L"Show Window";
    }
    AppendMenuW(menu, MF_STRING, MENU_VISIBLE, vis_label);
    AppendMenuW(menu, MF_STRING, MENU_NEW_WINDOW, L"New Window");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    for (size_t i = 0; i < t->device_count; ++i) {
        UINT flags = MF_STRING | (t->devices[i].active ? MF_CHECKED : 0);
        AppendMenuW(devices, flags, MENU_DEVICE + i, t->devices[i].label);
    }
    if (!t->device_count) {
        AppendMenuW(devices, MF_GRAYED, 0, L"(No ADB devices)");
    }
    if (!AppendMenuW(menu, MF_POPUP, (UINT_PTR) devices, L"Devices")) {
        DestroyMenu(devices);
        devices = NULL;
    }
    AppendMenuW(menu, MF_STRING, MENU_RECONNECT,
                t->window_count > 1 ? L"Reconnect All" : L"Reconnect");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    if (t->update_downloading) {
        AppendMenuW(menu, MF_STRING | MF_GRAYED, MENU_UPDATE,
                    L"Downloading update...");
    } else if (t->update_available && *t->update_version) {
        wchar_t label[64];
        wchar_t *wver = sc_str_to_wchars(t->update_version);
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
    UINT cmd = track_popup(t->hwnd, menu, devices, p);
    switch (cmd) {
        case 0:
            break;
        case MENU_VISIBLE:
            sc_push_event(any_visible ? SC_EVENT_UI_HIDE_TO_TRAY
                                      : SC_EVENT_UI_SHOW_FROM_TRAY);
            break;
        case MENU_NEW_WINDOW:
            sc_push_event(SC_EVENT_UI_NEW_WINDOW);
            break;
        case MENU_RECONNECT:
            sc_push_event(SC_EVENT_UI_RECONNECT_ALL);
            break;
        case MENU_UPDATE:
            sc_push_event(t->update_available ? SC_EVENT_UI_INSTALL_UPDATE
                                              : SC_EVENT_UI_CHECK_UPDATES);
            break;
        case MENU_EXIT:
            sc_push_event(SC_EVENT_UI_EXIT);
            break;
        default: {
            size_t idx = cmd - MENU_DEVICE;
            if (idx < t->device_count) {
                char *serial = strdup(t->devices[idx].serial);
                if (serial && !sc_push_event_with_data(
                        SC_EVENT_UI_TRAY_SELECT_DEVICE, serial)) {
                    free(serial);
                }
            }
            break;
        }
    }
}

static LRESULT CALLBACK
tray_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    struct sc_win_tray *t = (void *) GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!t) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    if (msg == t->activate) {
        sc_push_event_with_data(SC_EVENT_UI_IPC_LAUNCH, NULL);
        return 0;
    }
    if (msg == t->shutdown_msg) {
        sc_push_event(SC_EVENT_UI_EXIT);
        return 0;
    }
    if (msg == t->taskbar) {
        Shell_NotifyIconW(NIM_ADD, &t->tray);
        return 0;
    }
    switch (msg) {
        case TRAY_CALLBACK:
            if (lp == WM_LBUTTONUP || lp == WM_LBUTTONDBLCLK) {
                sc_push_event(SC_EVENT_UI_SHOW_FROM_TRAY);
            } else if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) {
                tray_menu(t);
            }
            return 0;
        case WM_COPYDATA: {
            const COPYDATASTRUCT *cds = (const COPYDATASTRUCT *) lp;
            if (cds && cds->dwData == SC_IPC_OPEN_WINDOW) {
                char *serial = NULL;
                if (cds->lpData && cds->cbData > 0) {
                    size_t max_len = MIN((size_t) cds->cbData, 127u);
                    const char *raw = cds->lpData;
                    size_t len = strnlen(raw, max_len);
                    if (len > 0) {
                        serial = malloc(len + 1);
                        if (serial) {
                            memcpy(serial, raw, len);
                            serial[len] = '\0';
                        }
                    }
                }
                if (!sc_push_event_with_data(SC_EVENT_UI_IPC_LAUNCH, serial)) {
                    free(serial);
                }
                return TRUE;
            }
            return FALSE;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static LRESULT CALLBACK
host_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    struct sc_win_host *h = (void *) GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!h) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    if (!h->borderless && !h->fullscreen) {
        if (msg == WM_NCCALCSIZE && wp) {
            // Retain the system borders, including the maximized frame inset.
            RECT *r = &((NCCALCSIZE_PARAMS *) lp)->rgrc[0];
            LONG top = r->top;
            LONG left = r->left;
            DefWindowProcW(hwnd, msg, wp, lp);
            r->top = top + (IsZoomed(hwnd) ? r->left - left : 0);
            return 0;
        }
        if (msg == WM_NCHITTEST) {
            POINT pt = mouse_point(lp);
            ScreenToClient(hwnd, &pt);
            RECT rc;
            GetClientRect(hwnd, &rc);
            if (PtInRect(&rc, pt)) {
                if (!IsZoomed(hwnd) && pt.y < px(h, 5)) {
                    return pt.x < px(h, 12) ? HTTOPLEFT
                         : pt.x >= rc.right - px(h, 12) ? HTTOPRIGHT : HTTOP;
                }
                if (pt.y < px(h, BAR_HEIGHT_DIP)
                        && ChildWindowFromPoint(h->bar_hwnd, pt) == h->bar_hwnd) {
                    return HTCAPTION;
                }
                return HTCLIENT;
            }
        }
    }
    if (msg == h->activate) {
        sc_push_event_with_data(SC_EVENT_UI_IPC_LAUNCH, NULL);
        return 0;
    }
    if (msg == h->shutdown_msg) {
        sc_push_event(SC_EVENT_UI_EXIT);
        return 0;
    }
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            HBRUSH brush = sc_fluent_brush(dc, h->theme.colors.stroke);
            FillRect(dc, &h->terminal_edge, brush);
            FillRect(dc, &h->panel_edge, brush);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_SETCURSOR:
            if ((HWND) wp == hwnd && LOWORD(lp) == HTCLIENT) {
                POINT pt;
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                if (PtInRect(&h->panel_edge, pt) || PtInRect(&h->terminal_edge, pt)) {
                    SetCursor(LoadCursorW(NULL, PtInRect(&h->panel_edge, pt)
                                              ? IDC_SIZEWE : IDC_SIZENS));
                    return TRUE;
                }
            }
            break;
        case WM_LBUTTONDOWN: {
            POINT pt = mouse_point(lp);
            if (PtInRect(&h->panel_edge, pt)) {
                h->resizing = SPLIT_PANEL;
                h->drag_offset = pt.x - h->panel_edge.left;
            } else if (PtInRect(&h->terminal_edge, pt)) {
                h->resizing = SPLIT_TERMINAL;
                h->drag_offset = pt.y - h->terminal_edge.top;
            } else {
                break;
            }
            SetCapture(hwnd);
            return 0;
        }
        case WM_MOUSEMOVE:
        case WM_LBUTTONUP:
            if (h->resizing && GetCapture() == hwnd) {
                POINT pt = mouse_point(lp);
                RECT rc;
                GetClientRect(hwnd, &rc);
                if (h->resizing == SPLIT_PANEL) {
                    int width = rc.right - pt.x + h->drag_offset;
                    h->panel_width = MAX(MIN_PANEL_DIP,
                        MulDiv(MIN(width, rc.right - px(h, 120)), 96, h->theme.dpi));
                } else {
                    int height = rc.bottom - pt.y + h->drag_offset
                               - active_statusbar_height(h);
                    int limit = rc.bottom - px(h, BAR_HEIGHT_DIP + 70)
                              - active_statusbar_height(h);
                    h->terminal_height = MAX(MIN_TERMINAL_DIP,
                        MulDiv(MIN(height, limit), 96, h->theme.dpi));
                }
                layout(h);
                if (msg == WM_LBUTTONUP) {
                    ReleaseCapture();
                }
                return 0;
            }
            break;
        case WM_CAPTURECHANGED:
            if (h->resizing) {
                h->resizing = SPLIT_NONE;
                sc_push_window_event(SC_EVENT_UI_SETTINGS_CHANGED, h->id);
            }
            break;
        case WM_CLOSE:
            sc_push_window_event(SC_EVENT_UI_CLOSE_WINDOW, h->id);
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
                    px(h, 300) + MIN(active_panel_width(h), px(h, MIN_PANEL_DIP)),
                    px(h, 180) + active_statusbar_height(h)
                    + MIN(terminal_height(h), px(h, MIN_TERMINAL_DIP)),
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
                       + px(h, BAR_HEIGHT_DIP) + active_statusbar_height(h) + terminal_height(h);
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
            sc_push_window_event(SC_EVENT_UI_APPEARANCE_CHANGED, h->id);
            break;
        case WM_EXITSIZEMOVE:
            sc_push_window_event(SC_EVENT_UI_SETTINGS_CHANGED, h->id);
            return 0;
        case WM_DPICHANGED: {
            RECT *r = (void *) lp;
            set_dpi(h, HIWORD(wp));
            sc_push_window_event(SC_EVENT_UI_APPEARANCE_CHANGED, h->id);
            SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left,
                         r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_SIZE:
            if (h->maximize && wp != SIZE_MINIMIZED) {
                SetWindowTextW(h->maximize, IsZoomed(hwnd) ? L"Restore" : L"Maximize");
                InvalidateRect(h->maximize, NULL, FALSE);
            }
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
           + px(h, BAR_HEIGHT_DIP) + active_statusbar_height(h) + terminal_height(h);
    int maxw = work.right - work.left - dx;
    int maxh = work.bottom - work.top - dy;
    if (maxw < 1 || maxh < 1) {
        return;
    }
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
    cancel_panel_drag(h);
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
                if (!ctrl) {
                    // A missing row would shift every subsequent command ID.
                    break;
                }
                SetWindowSubclass(ctrl, command_item_proc, created, (DWORD_PTR) h);
                items[created].hwnd = ctrl;
                items[created].kind = c->kind;
                items[created].pin = c->pin;
                items[created].options = c->options;
                if (c->kind == SC_CMD_KIND_COMMAND) {
                    EnableWindow(ctrl, sc_adb_cmd_enabled(c->options, h->online,
                                                          h->rooted));
                }
                ++created;
            }
            h->cmd_items = items;
            h->cmd_count = created;
        }
    }
    layout_panel_contents(h);
}

static const struct {
    unsigned flag;
    const wchar_t *label;
} cmd_options[] = {
    {SC_CMD_DEVICE_REQUIRED, L"Device required"},
    {SC_CMD_ROOT_REQUIRED, L"Root required"},
    {SC_CMD_DOUBLE_CHECK, L"Double check"},
};

struct cmd_dlg_state {
    enum sc_cmd_pin default_pin;
    HWND checks[ARRAY_LEN(cmd_options)];
    struct sc_custom_adb_cmd_list *cmds;
    int index; // -1 for a new command
    HWND target, lbl_target;
    HWND name_hwnd, text_hwnd, btn_device;
    struct sc_fluent_theme theme;
    HWND lbl_name, lbl_cmd, hint;
    bool modified;
    bool done;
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
target_hint(struct cmd_dlg_state *st) {
    int target = SendMessageW(st->target, CB_GETCURSEL, 0, 0);
    ShowWindow(st->btn_device, target == SC_TARGET_CMD ? SW_SHOW : SW_HIDE);
    SetWindowTextW(st->hint, target == SC_TARGET_SERIAL
        ? L"Open a COM port in the Serial tab first. Lines end with CRLF."
        : target == SC_TARGET_POWERSHELL
        ? L"$env:dev refers to the active device."
        : L"%dev% refers to the active device.");
}

static void
dlg_layout(HWND dlg, struct cmd_dlg_state *st, UINT dpi) {
    struct sc_fluent_theme old = st->theme;
    sc_fluent_set_dpi(&st->theme, dpi);
    for (HWND child = GetWindow(dlg, GW_CHILD); child;
            child = GetWindow(child, GW_HWNDNEXT)) {
        HFONT font = child == st->text_hwnd ? st->theme.mono
                   : child == st->hint ? st->theme.caption : st->theme.body;
        SendMessageW(child, WM_SETFONT, (WPARAM) font, FALSE);
    }
    sc_fluent_destroy_fonts(&old);
    size_combo(st->target, dpi);

    RECT cr;
    GetClientRect(dlg, &cr);
    bool compact = cr.bottom < MulDiv(310, dpi, 96);
    int pad = MulDiv(compact ? 10 : 20, dpi, 96);
    int gap = MulDiv(compact ? 6 : 8, dpi, 96);
    int btn = MulDiv(32, dpi, 96);
    int label = MulDiv(24, dpi, 96);
    int right = cr.right - pad;
    int y = pad;
    int target_w = MIN(MulDiv(156, dpi, 96), (right - pad) / 2);
    int target_x = right - target_w;
    int name_w = target_x - pad - 2 * gap;
    MoveWindow(st->lbl_target, target_x, y, target_w, label, TRUE);
    MoveWindow(st->lbl_name, pad, y, name_w, label, TRUE);
    y += label + gap / 2;
    int edit_pad = MulDiv(6, dpi, 96);
    MoveWindow(st->name_hwnd, pad, y + edit_pad, name_w, btn - edit_pad * 2, TRUE);
    MoveWindow(st->target, target_x, y, target_w, btn * 5, TRUE);
    y += btn + gap;
    int check_w = (right - pad) / (int) ARRAY_LEN(st->checks);
    for (size_t i = 0; i < ARRAY_LEN(st->checks); ++i) {
        MoveWindow(st->checks[i], pad + (int) i * check_w, y, check_w, label, TRUE);
    }
    y += label + gap;
    MoveWindow(st->lbl_cmd, pad, y, name_w, btn, TRUE);
    MoveWindow(st->btn_device, right - target_w, y, target_w, btn, TRUE);
    y += btn + gap;
    int btn_y = cr.bottom - pad - btn;
    ShowWindow(st->hint, compact ? SW_HIDE : SW_SHOW);
    int hint_y = compact ? btn_y - gap : btn_y - label - gap * 2;
    MoveWindow(st->text_hwnd, pad, y, right - pad, MAX(1, hint_y - gap - y), TRUE);
    MoveWindow(st->hint, pad, hint_y, right - pad, label, TRUE);
    int bw = MIN(MulDiv(96, dpi, 96), (right - pad - gap) / 2);
    MoveWindow(GetDlgItem(dlg, IDC_CMD_BTN_SAVE), right - 2 * bw - gap,
               btn_y, bw, btn, TRUE);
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
    HWND fields[] = {st->name_hwnd, st->text_hwnd};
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
                bool primary = di->CtlID == IDC_CMD_BTN_SAVE;
                draw_button(&st->theme, di, NULL, false, primary, false);
            } else {
                draw_list_item(&st->theme, di);
            }
            return TRUE;
        }
        case WM_COMMAND: {
            UINT id = LOWORD(wp);
            UINT code = HIWORD(wp);
            if (code == EN_SETFOCUS || code == EN_KILLFOCUS) {
                InvalidateRect(hwnd, NULL, FALSE);
            }
            if ((HWND) lp == st->target && code == CBN_SELCHANGE) {
                target_hint(st);
                return 0;
            }
            if (id == IDC_CMD_BTN_DEVICE && code == BN_CLICKED) {
                char *text = get_edit_utf8(st->text_hwnd);
                char *updated = text ? sc_adb_cmds_add_device(text) : NULL;
                if (updated && strcmp(text, updated)) {
                    wchar_t *wide = sc_str_to_wchars(updated);
                    if (wide) {
                        SendMessageW(st->text_hwnd, EM_SETSEL, 0, -1);
                        SendMessageW(st->text_hwnd, EM_REPLACESEL, TRUE, (LPARAM) wide);
                        free(wide);
                    }
                }
                free(updated);
                free(text);
                SetFocus(st->text_hwnd);
                return 0;
            }
            if (id == IDC_CMD_BTN_SAVE && code == BN_CLICKED) {
                char *name = get_edit_utf8(st->name_hwnd);
                char *cmd = get_edit_utf8(st->text_hwnd);
                if (dlg_validate_inputs(hwnd, name, cmd)) {
                    if (st->index < 0) {
                        st->modified = sc_adb_cmds_add_ex(st->cmds, name, cmd,
                                                         st->default_pin);
                    } else if (sc_adb_cmds_update(st->cmds, st->index, name, cmd)) {
                        st->modified = true;
                    }
                    if (st->modified) {
                        size_t i = st->index < 0 ? st->cmds->count - 1
                                                : (size_t) st->index;
                        unsigned options = 0;
                        for (size_t j = 0; j < ARRAY_LEN(st->checks); ++j) {
                            if (SendMessageW(st->checks[j], BM_GETCHECK, 0, 0)
                                    == BST_CHECKED) {
                                options |= cmd_options[j].flag;
                            }
                        }
                        st->cmds->items[i].options = options;
                        st->cmds->items[i].target =
                            SendMessageW(st->target, CB_GETCURSEL, 0, 0);
                        st->done = true;
                    } else {
                        MessageBoxW(hwnd, L"Check the name and command length.",
                                    L"Could not save command", MB_OK | MB_ICONWARNING);
                    }
                }
                free(name);
                free(cmd);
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
sc_win_host_edit_command(struct sc_win_host *h,
                         struct sc_custom_adb_cmd_list *cmds, int index,
                         enum sc_cmd_pin default_pin) {
    if (!h || !cmds || (index >= 0 && ((size_t) index >= cmds->count
            || cmds->items[index].kind != SC_CMD_KIND_COMMAND))) {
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
    int dh = MIN(px(h, 428), work.bottom - work.top);
    RECT owner_rc;
    GetWindowRect(h->hwnd, &owner_rc);
    int x = owner_rc.left + ((owner_rc.right - owner_rc.left) - dw) / 2;
    int y = owner_rc.top + ((owner_rc.bottom - owner_rc.top) - dh) / 2;
    x = CLAMP(x, work.left, MAX(work.left, work.right - dw));
    y = CLAMP(y, work.top, MAX(work.top, work.bottom - dh));

    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME, CMD_DIALOG_CLASS,
        index < 0 ? L"Add command" : L"Edit command",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
        x, y, dw, dh, h->hwnd, NULL, inst, NULL);
    if (!dlg) {
        return false;
    }

    struct cmd_dlg_state st = {
        .cmds = cmds,
        .default_pin = default_pin,
        .index = index,
    };
    SetWindowLongPtrW(dlg, GWLP_USERDATA, (LONG_PTR) &st);

    st.theme.colors = h->theme.colors;
    sc_fluent_apply_frame(dlg, &st.theme.colors);
    DWORD child = WS_CHILD | WS_VISIBLE;
    DWORD input = child | WS_TABSTOP;
    st.lbl_name = CreateWindowExW(0, WC_STATIC, L"Name", child,
        0, 0, 1, 1, dlg, NULL, inst, NULL);
    st.lbl_target = CreateWindowExW(0, WC_STATIC, L"Target", child,
        0, 0, 1, 1, dlg, NULL, inst, NULL);
    st.target = CreateWindowExW(0, WC_COMBOBOX, NULL,
        input | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS,
        0, 0, 1, 1, dlg, NULL, inst, NULL);
    track_control(st.target, &st.theme);
    SendMessageW(st.target, CB_ADDSTRING, 0, (LPARAM) L"CMD");
    SendMessageW(st.target, CB_ADDSTRING, 0, (LPARAM) L"PowerShell");
    SendMessageW(st.target, CB_ADDSTRING, 0, (LPARAM) L"Serial");
    SendMessageW(st.target, CB_SETCURSEL,
                 index < 0 ? SC_TARGET_CMD : cmds->items[index].target, 0);
    st.name_hwnd = CreateWindowExW(0, WC_EDIT, NULL, input | ES_AUTOHSCROLL,
        0, 0, 1, 1, dlg, (HMENU) (INT_PTR) IDC_CMD_NAME, inst, NULL);
    for (size_t i = 0; i < ARRAY_LEN(cmd_options); ++i) {
        HWND check = CreateWindowExW(0, WC_BUTTON, cmd_options[i].label,
            input | BS_AUTOCHECKBOX, 0, 0, 1, 1, dlg, NULL, inst, NULL);
        st.checks[i] = check;
        SetWindowTheme(check, L"", L"");
        if (index >= 0 && (cmds->items[index].options & cmd_options[i].flag)) {
            SendMessageW(check, BM_SETCHECK, BST_CHECKED, 0);
        }
    }

    st.lbl_cmd = CreateWindowExW(0, WC_STATIC, L"Command", child,
        0, 0, 1, 1, dlg, NULL, inst, NULL);
    st.text_hwnd = CreateWindowExW(0, WC_EDIT, NULL,
        input | ES_MULTILINE | ES_AUTOVSCROLL | ES_AUTOHSCROLL
              | ES_WANTRETURN | WS_VSCROLL | WS_HSCROLL,
        0, 0, 1, 1, dlg, (HMENU) (INT_PTR) IDC_CMD_TEXT, inst, NULL);
    st.hint = CreateWindowExW(0, WC_STATIC,
        L"%dev% refers to the active device.",
        child, 0, 0, 1, 1, dlg, NULL, inst, NULL);

    const struct {
        int id;
        const wchar_t *text;
    } buttons[] = {
        {IDC_CMD_BTN_DEVICE, L"Insert -s %dev%"},
        {IDC_CMD_BTN_SAVE, index < 0 ? L"Add" : L"Save"},
        {IDC_CMD_BTN_CLOSE, L"Cancel"},
    };
    for (size_t i = 0; i < ARRAY_LEN(buttons); ++i) {
        HWND btn = CreateWindowExW(0, WC_BUTTON, buttons[i].text, input | BS_OWNERDRAW,
            0, 0, 1, 1, dlg, (HMENU) (INT_PTR) buttons[i].id, inst, NULL);
        track_control(btn, NULL);
    }
    st.btn_device = GetDlgItem(dlg, IDC_CMD_BTN_DEVICE);
    theme_scrollbars(st.text_hwnd, &st.theme.colors);
    target_hint(&st);
    dlg_layout(dlg, &st, sc_fluent_dpi(dlg));
    if (index >= 0) {
        const struct sc_custom_adb_cmd *item = &cmds->items[index];
        set_edit_utf8(st.name_hwnd, item->name, false);
        set_edit_utf8(st.text_hwnd, item->command, true);
    }
    EnableWindow(h->hwnd, FALSE);
    ShowWindow(dlg, SW_SHOW);
    SetFocus(st.name_hwnd);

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

    return st.modified;
}

void
sc_win_tray_set_update_state(struct sc_win_tray *t, bool available,
                             bool downloading, const char *version) {
    if (!t) {
        return;
    }
    t->update_available = available;
    t->update_downloading = downloading;
    if (version && *version) {
        snprintf(t->update_version, sizeof(t->update_version), "%s", version);
    } else if (!available) {
        t->update_version[0] = '\0';
    }
}

void
sc_win_tray_notify(struct sc_win_tray *t, const char *title, const char *body) {
    if (!t || !t->tray.hWnd || !title || !body) {
        return;
    }
    wchar_t *wtitle = sc_str_to_wchars(title);
    wchar_t *wbody = sc_str_to_wchars(body);
    if (wtitle && wbody) {
        UINT orig_flags = t->tray.uFlags;
        t->tray.uFlags |= NIF_INFO;
        t->tray.dwInfoFlags = NIIF_INFO;
        wcsncpy(t->tray.szInfoTitle, wtitle, ARRAY_LEN(t->tray.szInfoTitle) - 1);
        t->tray.szInfoTitle[ARRAY_LEN(t->tray.szInfoTitle) - 1] = L'\0';
        wcsncpy(t->tray.szInfo, wbody, ARRAY_LEN(t->tray.szInfo) - 1);
        t->tray.szInfo[ARRAY_LEN(t->tray.szInfo) - 1] = L'\0';
        Shell_NotifyIconW(NIM_MODIFY, &t->tray);
        t->tray.uFlags = orig_flags;
        t->tray.szInfoTitle[0] = L'\0';
        t->tray.szInfo[0] = L'\0';
    }
    free(wtitle);
    free(wbody);
}

void
sc_win_tray_update(struct sc_win_tray *t,
                   const struct sc_adb_device_list *list,
                   const char *const *active_serials,
                   size_t active_count,
                   size_t window_count,
                   size_t visible_count,
                   size_t connected_count,
                   size_t connecting_count,
                   const char *single_name) {
    if (!t) {
        return;
    }
    t->window_count = window_count;
    t->visible_count = visible_count;

    free(t->devices);
    t->devices = NULL;
    t->device_count = 0;

    if (list && list->count > 0) {
        struct tray_device_item *items = calloc(list->count, sizeof(*items));
        if (items) {
            for (size_t i = 0; i < list->count; ++i) {
                const struct sc_adb_entry *d = &list->items[i];
                snprintf(items[i].serial, sizeof(items[i].serial), "%s",
                         d->serial);
                char label[384];
                format_device_label(
                    label, sizeof(label), d->serial, d->model,
                    sc_adb_state_online(d->state) ? NULL : d->state,
                    d->is_tcpip);
                wchar_t *wlabel = sc_str_to_wchars(label);
                if (wlabel) {
                    wcsncpy(items[i].label, wlabel,
                            ARRAY_LEN(items[i].label) - 1);
                    items[i].label[ARRAY_LEN(items[i].label) - 1] = L'\0';
                    free(wlabel);
                }
                for (size_t j = 0; j < active_count; ++j) {
                    if (active_serials[j]
                            && strcmp(active_serials[j], d->serial) == 0) {
                        items[i].active = true;
                        break;
                    }
                }
            }
            t->devices = items;
            t->device_count = list->count;
        }
    }

    if (connected_count > 1) {
        swprintf(t->tray.szTip, ARRAY_LEN(t->tray.szTip),
                 L"jj-scrcpy \u2014 %zu devices connected", connected_count);
    } else if (connected_count == 1 || connecting_count == 1) {
        wchar_t *wide = (single_name && *single_name)
                      ? sc_str_to_wchars(single_name) : NULL;
        if (wide) {
            swprintf(t->tray.szTip, ARRAY_LEN(t->tray.szTip),
                     L"jj-scrcpy \u2014 %ls (%.90ls)",
                     connected_count == 1 ? L"Connected" : L"Connecting", wide);
            free(wide);
        } else {
            swprintf(t->tray.szTip, ARRAY_LEN(t->tray.szTip),
                     L"jj-scrcpy \u2014 %ls",
                     connected_count == 1 ? L"Connected" : L"Connecting");
        }
    } else if (connecting_count > 1) {
        swprintf(t->tray.szTip, ARRAY_LEN(t->tray.szTip),
                 L"jj-scrcpy \u2014 %zu devices connecting", connecting_count);
    } else {
        wcscpy(t->tray.szTip, L"jj-scrcpy \u2014 Waiting");
    }
    Shell_NotifyIconW(NIM_MODIFY, &t->tray);
}

static void
register_classes(void) {
    if (g_classes_registered) {
        return;
    }
    HINSTANCE instance = GetModuleHandleW(NULL);
    HICON icon = LoadIconW(instance, MAKEINTRESOURCEW(0));
    if (!icon) {
        icon = LoadIconW(NULL, IDI_APPLICATION);
    }
    WNDCLASSEXW wc = {
        .cbSize = sizeof(wc), .lpfnWndProc = tray_proc,
        .hInstance = instance, .hIcon = icon,
        .hCursor = LoadCursorW(NULL, IDC_ARROW), .lpszClassName = SC_TRAY_CLASS,
    };
    RegisterClassExW(&wc);
    wc.lpfnWndProc = host_proc;
    wc.lpszClassName = SC_HOST_CLASS;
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
    g_classes_registered = true;
}

struct sc_win_tray *
sc_win_tray_create(void) {
    register_classes();
    struct sc_win_tray *t = calloc(1, sizeof(*t));
    if (!t) {
        return NULL;
    }
    HINSTANCE instance = GetModuleHandleW(NULL);
    HICON icon = LoadIconW(instance, MAKEINTRESOURCEW(0));
    if (!icon) {
        icon = LoadIconW(NULL, IDI_APPLICATION);
    }
    t->activate = RegisterWindowMessageW(SC_ACTIVATE_MESSAGE);
    t->shutdown_msg = RegisterWindowMessageW(SC_SHUTDOWN_MESSAGE);
    t->taskbar = RegisterWindowMessageW(L"TaskbarCreated");
    // Hidden normal top-level window (not HWND_MESSAGE) so FindWindowW and
    // TaskbarCreated broadcasts reach it.
    t->hwnd = CreateWindowExW(0, SC_TRAY_CLASS, L"jj-scrcpy", WS_OVERLAPPED,
                              0, 0, 0, 0, NULL, NULL, instance, NULL);
    if (!t->hwnd || !t->activate || !t->shutdown_msg || !t->taskbar) {
        sc_win_tray_destroy(t);
        return NULL;
    }
    SetWindowLongPtrW(t->hwnd, GWLP_USERDATA, (LONG_PTR) t);
    t->tray = (NOTIFYICONDATAW) {
        .cbSize = sizeof(t->tray), .hWnd = t->hwnd, .uID = 1,
        .uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP,
        .uCallbackMessage = TRAY_CALLBACK, .hIcon = icon,
        .szTip = L"jj-scrcpy \u2014 Waiting",
    };
    if (!Shell_NotifyIconW(NIM_ADD, &t->tray)) {
        LOGW("Could not add notification icon, waiting for TaskbarCreated");
    }
    return t;
}

void
sc_win_tray_destroy(struct sc_win_tray *t) {
    if (!t) {
        return;
    }
    if (t->tray.hWnd) {
        Shell_NotifyIconW(NIM_DELETE, &t->tray);
    }
    if (t->hwnd) {
        DestroyWindow(t->hwnd);
    }
    free(t->devices);
    free(t);
}

void
sc_win_host_visible(struct sc_win_host *h, bool visible) {
    ShowWindow(h->hwnd, !visible ? SW_HIDE : IsIconic(h->hwnd) ? SW_RESTORE : SW_SHOW);
    if (visible) {
        SetForegroundWindow(h->hwnd);
        focus_canvas(h);
    }
}

bool
sc_win_host_is_visible(struct sc_win_host *h) {
    return h && h->hwnd && IsWindowVisible(h->hwnd) != FALSE;
}

bool
sc_win_host_get_rect(struct sc_win_host *h, RECT *out) {
    if (!h || !h->hwnd || !out) {
        return false;
    }
    return GetWindowRect(h->hwnd, out) != FALSE;
}

static void
add_item(struct sc_win_host *h, const char *serial, const char *model,
         const char *state, bool wifi) {
    char label[384];
    format_device_label(label, sizeof(label), serial, model, state, wifi);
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
    if (h->online != fsm->online || h->rooted != fsm->rooted) {
        h->online = fsm->online;
        h->rooted = fsm->rooted;
        for (size_t i = 0; i < h->cmd_count; ++i) {
            struct cmd_ui_item *item = &h->cmd_items[i];
            if (item->kind == SC_CMD_KIND_COMMAND) {
                EnableWindow(item->hwnd, sc_adb_cmd_enabled(item->options,
                                                           h->online, h->rooted));
            }
        }
    }
    sc_terminal_device(h->terminal, fsm->online ? fsm->target_serial : "");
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
        SendMessageW(h->combo_hwnd, CB_SETCURSEL, 0, 0);
    } else if (!*h->target) {
        SendMessageW(h->combo_hwnd, CB_SETCURSEL, (WPARAM) -1, 0);
    } else {
        size_t sel = 0;
        while (sel < h->count && strcmp(h->target, h->serials[sel])) {
            ++sel;
        }
        SendMessageW(h->combo_hwnd, CB_SETCURSEL, sel < h->count ? sel : 0, 0);
    }
    SendMessageW(h->combo_hwnd, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(h->combo_hwnd, NULL, TRUE);

    if (h->auto_root != fsm->auto_root) {
        h->auto_root = fsm->auto_root;
        InvalidateRect(h->root_toggle, NULL, FALSE);
    }
    h->connection = fsm->state;
    InvalidateRect(h->statusbar_hwnd, NULL, FALSE);
}

struct sc_win_host *
sc_win_host_create(uint32_t id, const struct scrcpy_options *options,
                   const struct sc_ui_settings *settings,
                   const RECT *anchor_rect) {
    INITCOMMONCONTROLSEX controls = {sizeof(controls), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&controls);
    register_classes();
    struct sc_win_host *h = calloc(1, sizeof(*h));
    if (!h) {
        return NULL;
    }
    h->id = id;
    h->terminal_expanded = !settings || !settings->terminal_collapsed;
    h->panel_width = settings && settings->panel_width_dip >= MIN_PANEL_DIP
                   ? settings->panel_width_dip : PANEL_WIDTH_DIP;
    h->terminal_height = settings && settings->terminal_height_dip >= MIN_TERMINAL_DIP
                       ? settings->terminal_height_dip : 196;
    if (settings) {
        h->panel_expanded = settings->panel_expanded;
    }
    HINSTANCE instance = GetModuleHandleW(NULL);

    h->activate = RegisterWindowMessageW(SC_ACTIVATE_MESSAGE);
    h->shutdown_msg = RegisterWindowMessageW(SC_SHUTDOWN_MESSAGE);
    h->initial_x = anchor_rect ? SC_WINDOW_POSITION_UNDEFINED : options->window_x;
    h->initial_y = anchor_rect ? SC_WINDOW_POSITION_UNDEFINED : options->window_y;
    h->borderless = options->window_borderless;
    h->lock_aspect = options->window_aspect_ratio_lock;
    DWORD style = options->window_borderless ? WS_POPUP : WS_OVERLAPPEDWINDOW;
    h->hwnd = CreateWindowExW(options->always_on_top ? WS_EX_TOPMOST : 0,
        SC_HOST_CLASS, L"jj-scrcpy", style | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 420, 820, NULL, NULL, instance, NULL);
    if (!h->hwnd || !h->activate || !h->shutdown_msg) {
        goto fail;
    }
    if (!fluent_acquire()) {
        goto fail;
    }
    h->theme.colors = sc_fluent_colors();
    sc_fluent_apply_frame(h->hwnd, &h->theme.colors);
    h->theme.dpi = sc_fluent_dpi(h->hwnd);
    RECT work;
    if (anchor_rect) {
        MONITORINFO mi = {.cbSize = sizeof(mi)};
        GetMonitorInfoW(MonitorFromRect(anchor_rect, MONITOR_DEFAULTTONEAREST), &mi);
        work = mi.rcWork;
    } else {
        work = monitor_rect(h->hwnd, false);
    }
    int max_w = MAX(1, work.right - work.left);
    int max_h = MAX(1, work.bottom - work.top);
    int min_w = px(h, 300) + MIN(active_panel_width(h), px(h, MIN_PANEL_DIP));
    int min_h = px(h, 180) + active_statusbar_height(h)
                    + MIN(terminal_height(h), px(h, MIN_TERMINAL_DIP));
    bool has_cli_size = options->window_width > 0
                     || options->window_height > 0;
    int w, ht;
    if (!has_cli_size && settings && settings->has_window_size) {
        w = CLAMP(settings->window_w, MIN(min_w, max_w), max_w);
        ht = CLAMP(settings->window_h, MIN(min_h, max_h), max_h);
    } else {
        int base_w = 420 + (h->panel_expanded ? h->panel_width : 0);
        w = MIN(px(h, base_w), max_w);
        ht = MIN(px(h, 820), max_h);
    }
    int pos_x = (work.left + work.right - w) / 2;
    int pos_y = (work.top + work.bottom - ht) / 2;
    if (anchor_rect) {
        int gap = px(h, 12);
        int right_x = anchor_rect->right + gap;
        int left_x = anchor_rect->left - gap - w;
        if (right_x + w <= work.right) {
            pos_x = right_x;
            pos_y = CLAMP((int) anchor_rect->top, work.top,
                          MAX(work.top, work.bottom - ht));
        } else if (left_x >= work.left) {
            pos_x = left_x;
            pos_y = CLAMP((int) anchor_rect->top, work.top,
                          MAX(work.top, work.bottom - ht));
        } else {
            int step = px(h, 36);
            pos_x = CLAMP((int) anchor_rect->left + step, work.left,
                          MAX(work.left, work.right - w));
            pos_y = CLAMP((int) anchor_rect->top + step, work.top,
                          MAX(work.top, work.bottom - ht));
        }
    }
    MoveWindow(h->hwnd, pos_x, pos_y, w, ht, FALSE);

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
    h->terminal_toggle = CreateWindowExW(0, WC_BUTTON,
        h->terminal_expanded ? L"Hide terminal" : L"Show terminal",
        child | BS_OWNERDRAW, 0, 0, 1, 1, h->bar_hwnd, NULL, instance, NULL);
    h->toggle_hwnd = CreateWindowExW(0, WC_BUTTON,
        h->panel_expanded ? L"Hide commands" : L"Show commands",
        child | BS_OWNERDRAW, 0, 0, 1, 1, h->bar_hwnd, NULL, instance, NULL);
    if (!h->borderless) {
        HWND *buttons[] = {&h->minimize, &h->maximize, &h->close_btn};
        const wchar_t *labels[] = {L"Minimize", L"Maximize", L"Close"};
        for (size_t i = 0; i < ARRAY_LEN(buttons); ++i) {
            HWND btn = CreateWindowExW(0, WC_BUTTON, labels[i], child | BS_OWNERDRAW,
                                      0, 0, 1, 1, h->bar_hwnd, NULL, instance, NULL);
            if (!btn) {
                goto fail;
            }
            *buttons[i] = btn;
            track_control(btn, NULL);
        }
    }
    h->root_toggle = CreateWindowExW(0, WC_BUTTON, L"Auto Root",
        child | BS_OWNERDRAW, 0, 0, 1, 1, h->panel_hwnd, NULL, instance, NULL);
    h->add_hwnd = CreateWindowExW(0, WC_BUTTON, L"Add command",
        child | BS_OWNERDRAW, 0, 0, 1, 1, h->panel_hwnd, NULL, instance, NULL);
    h->panel_title_hwnd = CreateWindowExW(0, WC_STATIC, L"Commands",
        child | SS_LEFT | SS_CENTERIMAGE | SS_NOTIFY,
        0, 0, 1, 1, h->panel_hwnd, NULL, instance, NULL);
    h->panel_empty_hwnd = CreateWindowExW(0, WC_BUTTON, L"Add command",
        child | BS_OWNERDRAW, 0, 0, 1, 1, h->panel_mid_hwnd, NULL, instance, NULL);

    h->terminal = sc_terminal_create(h->hwnd, &h->theme);
    if (!h->root_toggle || !h->terminal_toggle || !h->terminal || !h->bar_hwnd
            || !h->canvas_hwnd || !h->panel_hwnd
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
    track_control(h->root_toggle, NULL);
    track_control(h->terminal_toggle, NULL);
    track_control(h->toggle_hwnd, NULL);
    track_control(h->add_hwnd, NULL);
    track_control(h->panel_empty_hwnd, NULL);
    set_dpi(h, h->theme.dpi);
    SetWindowPos(h->hwnd, NULL, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE
                 | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    h->tooltip_hwnd = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASS, NULL,
        WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT, CW_USEDEFAULT,
        CW_USEDEFAULT, CW_USEDEFAULT, h->hwnd, NULL, instance, NULL);
    add_tooltip(h, h->refresh_hwnd, L"Refresh and reconnect");
    add_tooltip(h, h->root_toggle, L"Auto Root (adb root before mirroring)");
    add_tooltip(h, h->terminal_toggle, L"Toggle terminal");
    add_tooltip(h, h->toggle_hwnd, L"Toggle command panel");
    add_tooltip(h, h->add_hwnd, L"Add command");
    return h;

fail:
    sc_win_host_destroy(h);
    return NULL;
}

void
sc_win_host_destroy(struct sc_win_host *h) {
    if (!h) {
        return;
    }
    sc_terminal_destroy(h->terminal);
    h->terminal = NULL;
    clear_cmd_buttons(h);
    if (h->hwnd) {
        DestroyWindow(h->hwnd);
    }
    sc_fluent_destroy_fonts(&h->theme);
    fluent_release();
    free(h->serials);
    free(h);
}
