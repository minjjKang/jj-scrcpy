#define UNICODE
#define _UNICODE
#include "win_host.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "events.h"
#include "util/log.h"
#include "util/str.h"

#ifndef WM_DPICHANGED
# define WM_DPICHANGED 0x02E0
#endif
#define TRAY_CALLBACK (WM_APP + 1)
#define BAR_CLASS L"ScrcpyTrayBar"
#define CANVAS_CLASS L"ScrcpyTrayCanvas"
#define PANEL_CLASS L"ScrcpyTrayPanel"
#define CMD_DIALOG_CLASS L"ScrcpyTrayCmdDialog"
#define BAR_HEIGHT_DIP 36
#define PANEL_WIDTH_DIP 210
#define PANEL_HEADER_DIP 36

enum { MENU_VISIBLE = 1, MENU_RECONNECT, MENU_UPDATE, MENU_EXIT, MENU_DEVICE };
enum { ID_PANEL_ADD = 2001, ID_PANEL_MANAGE = 2002, ID_CMD_BASE = 2100 };
enum {
    IDC_CMD_LIST = 3001,
    IDC_CMD_NAME,
    IDC_CMD_TEXT,
    IDC_CMD_BTN_ADD,
    IDC_CMD_BTN_SAVE,
    IDC_CMD_BTN_DELETE,
    IDC_CMD_BTN_RUN,
    IDC_CMD_BTN_CLOSE,
};

struct sc_win_host {
    HWND hwnd, bar_hwnd, canvas_hwnd, combo_hwnd, status_hwnd;
    HWND refresh_hwnd, toggle_hwnd;
    HWND panel_hwnd, panel_title_hwnd, panel_add_hwnd, panel_edit_hwnd;
    HWND panel_empty_hwnd;
    HWND *cmd_btns;
    size_t cmd_count;
    bool panel_expanded;
    int panel_scroll_y;
    int panel_content_h;
    UINT dpi, activate, shutdown_msg, taskbar;
    HFONT font;
    HBRUSH background;
    bool dark, fullscreen;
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

bool
sc_win_host_is_panel_expanded(struct sc_win_host *h) {
    return h->panel_expanded;
}

static int
px(struct sc_win_host *h, int n) {
    return MulDiv(n, (int) h->dpi, 96);
}

static int
active_panel_width(struct sc_win_host *h) {
    return (h->panel_expanded && !h->fullscreen) ? px(h, PANEL_WIDTH_DIP) : 0;
}

static RECT
monitor_rect(HWND hwnd, bool full) {
    MONITORINFO mi = {.cbSize = sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
    return full ? mi.rcMonitor : mi.rcWork;
}

static void
layout_panel_contents(struct sc_win_host *h) {
    if (!h->panel_hwnd) {
        return;
    }
    RECT rc;
    GetClientRect(h->panel_hwnd, &rc);
    int pw = rc.right;
    int ph = rc.bottom;
    int pad = px(h, 8);
    int header = px(h, PANEL_HEADER_DIP);
    int btn_h = px(h, 24);
    int edit_w = px(h, 46);
    int add_w = px(h, 26);
    int gap = px(h, 4);

    int edit_x = MAX(pad, pw - pad - edit_w);
    int add_x = MAX(pad, edit_x - gap - add_w);
    int title_w = MAX(1, add_x - pad - gap);
    MoveWindow(h->panel_title_hwnd, pad, 0, title_w, header - 1, TRUE);
    MoveWindow(h->panel_add_hwnd, add_x, px(h, 6), add_w, btn_h, TRUE);
    MoveWindow(h->panel_edit_hwnd, edit_x, px(h, 6), edit_w, btn_h, TRUE);

    int list_top = header + px(h, 8);
    int item_h = px(h, 30);
    int item_gap = px(h, 6);
    int item_w = MAX(1, pw - pad * 2);

    int total_content = list_top + pad;
    if (h->cmd_count > 0) {
        total_content = list_top
                      + (int) h->cmd_count * item_h
                      + (int) (h->cmd_count - 1) * item_gap
                      + pad;
    } else {
        total_content = list_top + px(h, 44);
    }
    h->panel_content_h = total_content;

    int max_scroll = MAX(0, total_content - ph);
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
        .nMax = MAX(0, total_content - 1),
        .nPage = (UINT) MAX(1, ph),
        .nPos = h->panel_scroll_y,
    };
    SetScrollInfo(h->panel_hwnd, SB_VERT, &si, TRUE);

    if (h->cmd_count == 0) {
        ShowWindow(h->panel_empty_hwnd, SW_SHOW);
        MoveWindow(h->panel_empty_hwnd, pad, list_top + px(h, 4),
                   item_w, px(h, 36), TRUE);
    } else {
        ShowWindow(h->panel_empty_hwnd, SW_HIDE);
        int y = list_top - h->panel_scroll_y;
        for (size_t i = 0; i < h->cmd_count; ++i) {
            MoveWindow(h->cmd_btns[i], pad, y, item_w, item_h, TRUE);
            y += item_h + item_gap;
        }
    }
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
    int panel_w = active_panel_width(h);
    if (bar) {
        int gap = px(h, 6);
        int button = px(h, 26);
        int status = px(h, 80);
        int combo = MAX(1, w - 5 * gap - status - 2 * button);
        MoveWindow(h->bar_hwnd, 0, 0, w, bar, TRUE);
        MoveWindow(h->combo_hwnd, gap, px(h, 6), combo, px(h, 260), TRUE);
        MoveWindow(h->status_hwnd, combo + 2 * gap, 0, status, bar - 1, TRUE);
        MoveWindow(h->refresh_hwnd, w - 2 * gap - 2 * button, px(h, 5),
                   button, button, TRUE);
        MoveWindow(h->toggle_hwnd, w - gap - button, px(h, 5),
                   button, button, TRUE);
    }
    int canvas_w = MAX(1, w - panel_w);
    int canvas_h = MAX(1, rc.bottom - bar);
    MoveWindow(h->canvas_hwnd, 0, bar, canvas_w, canvas_h, TRUE);
    if (panel_w > 0) {
        ShowWindow(h->panel_hwnd, SW_SHOW);
        MoveWindow(h->panel_hwnd, canvas_w, bar, panel_w, canvas_h, TRUE);
        layout_panel_contents(h);
    } else {
        ShowWindow(h->panel_hwnd, SW_HIDE);
    }
}

static void
set_dpi(struct sc_win_host *h, UINT dpi) {
    h->dpi = dpi;
    HFONT old = h->font;
    h->font = CreateFontW(-px(h, 13), 0, 0, 0, FW_NORMAL, FALSE, FALSE,
                          FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                          CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                          DEFAULT_PITCH, L"Segoe UI");
    HWND controls[] = {
        h->combo_hwnd, h->status_hwnd, h->refresh_hwnd, h->toggle_hwnd,
        h->panel_title_hwnd, h->panel_add_hwnd, h->panel_edit_hwnd,
        h->panel_empty_hwnd,
    };
    for (size_t i = 0; i < ARRAY_LEN(controls); ++i) {
        if (controls[i]) {
            SendMessageW(controls[i], WM_SETFONT, (WPARAM) h->font, TRUE);
        }
    }
    for (size_t i = 0; i < h->cmd_count; ++i) {
        SendMessageW(h->cmd_btns[i], WM_SETFONT, (WPARAM) h->font, TRUE);
    }
    if (old) {
        DeleteObject(old);
    }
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
    SetWindowTextW(h->toggle_hwnd, expand ? L"\u00ab" : L"\u00bb");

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
        case WM_CTLCOLORSTATIC:
            SetBkMode((HDC) wp, TRANSPARENT);
            SetTextColor((HDC) wp, h->dark ? RGB(230,230,230) : RGB(35,35,35));
            return (LRESULT) h->background;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            FillRect(dc, &rc, h->background);
            rc.top = rc.bottom - 1;
            SetDCBrushColor(dc, h->dark ? RGB(72,72,72) : RGB(208,208,208));
            FillRect(dc, &rc, GetStockObject(DC_BRUSH));
            EndPaint(hwnd, &ps);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void
scroll_panel_to(struct sc_win_host *h, int new_pos) {
    RECT rc;
    GetClientRect(h->panel_hwnd, &rc);
    int max_scroll = MAX(0, h->panel_content_h - rc.bottom);
    new_pos = CLAMP(new_pos, 0, max_scroll);
    if (new_pos != h->panel_scroll_y) {
        h->panel_scroll_y = new_pos;
        layout_panel_contents(h);
    }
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
                UINT id = LOWORD(wp);
                if (id == ID_PANEL_ADD) {
                    sc_push_event_with_data(SC_EVENT_UI_MANAGE_ADB_CMDS,
                                            (void *) (uintptr_t) 1);
                } else if (id == ID_PANEL_MANAGE) {
                    sc_push_event_with_data(SC_EVENT_UI_MANAGE_ADB_CMDS, NULL);
                } else if (id >= ID_CMD_BASE && id < ID_CMD_BASE + 1000) {
                    sc_push_event_with_data(SC_EVENT_UI_RUN_ADB_CMD,
                                            (void *) (uintptr_t) (id - ID_CMD_BASE));
                    focus_canvas(h);
                }
            }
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
        case WM_CTLCOLORSTATIC:
            SetBkMode((HDC) wp, TRANSPARENT);
            SetTextColor((HDC) wp, h->dark ? RGB(220,220,225) : RGB(45,45,45));
            return (LRESULT) h->background;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc;
            GetClientRect(hwnd, &rc);
            FillRect(dc, &rc, h->background);
            SetDCBrushColor(dc, h->dark ? RGB(72,72,72) : RGB(208,208,208));
            // Left divider
            RECT div_left = {0, 0, 1, rc.bottom};
            FillRect(dc, &div_left, GetStockObject(DC_BRUSH));
            // Header bottom divider
            int header = px(h, PANEL_HEADER_DIP);
            RECT div_hdr = {0, header - 1, rc.right, header};
            FillRect(dc, &div_hdr, GetStockObject(DC_BRUSH));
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
                    px(h, 180),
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
                       + px(h, BAR_HEIGHT_DIP);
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
        case WM_DPICHANGED: {
            RECT *r = (void *) lp;
            set_dpi(h, HIWORD(wp));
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
    int dy = outer.bottom - outer.top - inner.bottom + px(h, BAR_HEIGHT_DIP);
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
        if (h->cmd_btns[i]) {
            DestroyWindow(h->cmd_btns[i]);
        }
    }
    free(h->cmd_btns);
    h->cmd_btns = NULL;
    h->cmd_count = 0;
}

void
sc_win_host_set_commands(struct sc_win_host *h,
                         const struct sc_custom_adb_cmd_list *cmds) {
    if (!h || !h->panel_hwnd) {
        return;
    }
    clear_cmd_buttons(h);
    size_t count = cmds ? cmds->count : 0;
    if (count > 1000) {
        count = 1000;
    }
    if (count > 0) {
        HINSTANCE inst = GetModuleHandleW(NULL);
        HWND *btns = calloc(count, sizeof(*btns));
        if (btns) {
            size_t created = 0;
            for (size_t i = 0; i < count; ++i) {
                wchar_t *wname = sc_str_to_wchars(cmds->items[i].name);
                HWND b = CreateWindowExW(
                    0, WC_BUTTON, wname ? wname : L"Command",
                    WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | WS_TABSTOP,
                    0, 0, 1, 1, h->panel_hwnd,
                    (HMENU) (INT_PTR) (ID_CMD_BASE + created), inst, NULL);
                free(wname);
                if (b) {
                    SendMessageW(b, WM_SETFONT, (WPARAM) h->font, TRUE);
                    btns[created++] = b;
                }
            }
            h->cmd_btns = btns;
            h->cmd_count = created;
        }
    }
    layout_panel_contents(h);
}

struct cmd_dlg_state {
    struct sc_win_host *host;
    struct sc_custom_adb_cmd_list *cmds;
    HWND list_hwnd, name_hwnd, text_hwnd;
    HWND btn_save, btn_del, btn_run;
    HFONT font, mono_font;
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
    EnableWindow(st->btn_save, has_sel);
    EnableWindow(st->btn_del, has_sel);
    EnableWindow(st->btn_run, has_sel);
}

static void
dlg_reload_list(struct cmd_dlg_state *st, int select_idx) {
    SendMessageW(st->list_hwnd, LB_RESETCONTENT, 0, 0);
    for (size_t i = 0; i < st->cmds->count; ++i) {
        wchar_t *wname = sc_str_to_wchars(st->cmds->items[i].name);
        if (wname) {
            SendMessageW(st->list_hwnd, LB_ADDSTRING, 0, (LPARAM) wname);
            free(wname);
        }
    }
    if (select_idx >= 0 && (size_t) select_idx < st->cmds->count) {
        SendMessageW(st->list_hwnd, LB_SETCURSEL, select_idx, 0);
        set_edit_utf8(st->name_hwnd, st->cmds->items[select_idx].name, false);
        set_edit_utf8(st->text_hwnd, st->cmds->items[select_idx].command, true);
    } else {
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

static LRESULT CALLBACK
cmd_dlg_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    struct cmd_dlg_state *st = (void *) GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!st) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    switch (msg) {
        case WM_COMMAND: {
            UINT id = LOWORD(wp);
            UINT code = HIWORD(wp);
            if (id == IDC_CMD_LIST && code == LBN_SELCHANGE) {
                LRESULT sel = SendMessageW(st->list_hwnd, LB_GETCURSEL, 0, 0);
                if (sel != LB_ERR && (size_t) sel < st->cmds->count) {
                    set_edit_utf8(st->name_hwnd, st->cmds->items[sel].name, false);
                    set_edit_utf8(st->text_hwnd, st->cmds->items[sel].command, true);
                }
                dlg_sync_buttons(st);
                return 0;
            }
            if (id == IDC_CMD_BTN_ADD && code == BN_CLICKED) {
                char *name = get_edit_utf8(st->name_hwnd);
                char *cmd = get_edit_utf8(st->text_hwnd);
                if (dlg_validate_inputs(hwnd, name, cmd)) {
                    if (sc_adb_cmds_add(st->cmds, name, cmd)) {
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
                if (sel != LB_ERR && (size_t) sel < st->cmds->count) {
                    char *name = get_edit_utf8(st->name_hwnd);
                    char *cmd = get_edit_utf8(st->text_hwnd);
                    if (dlg_validate_inputs(hwnd, name, cmd)) {
                        if (sc_adb_cmds_update(st->cmds, (size_t) sel, name, cmd)) {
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
                if (sel != LB_ERR && (size_t) sel < st->cmds->count) {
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
        case WM_DESTROY:
            if (st->font) {
                DeleteObject(st->font);
                st->font = NULL;
            }
            if (st->mono_font) {
                DeleteObject(st->mono_font);
                st->mono_font = NULL;
            }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool
sc_win_host_manage_commands_dialog(struct sc_win_host *h,
                                   struct sc_custom_adb_cmd_list *cmds,
                                   bool add_mode, int *out_run_index) {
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
        .hbrBackground = (HBRUSH) (COLOR_BTNFACE + 1),
        .lpszClassName = CMD_DIALOG_CLASS,
    };
    RegisterClassExW(&wc);

    int dw = px(h, 540);
    int dh = px(h, 460);
    RECT owner_rc;
    GetWindowRect(h->hwnd, &owner_rc);
    int x = owner_rc.left + ((owner_rc.right - owner_rc.left) - dw) / 2;
    int y = owner_rc.top + ((owner_rc.bottom - owner_rc.top) - dh) / 2;
    RECT work = monitor_rect(h->hwnd, false);
    x = CLAMP(x, work.left, MAX(work.left, work.right - dw));
    y = CLAMP(y, work.top, MAX(work.top, work.bottom - dh));

    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME, CMD_DIALOG_CLASS, L"Manage Shell Commands",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        x, y, dw, dh, h->hwnd, NULL, inst, NULL);
    if (!dlg) {
        return false;
    }

    struct cmd_dlg_state st = {
        .host = h,
        .cmds = cmds,
        .run_index = -1,
    };
    SetWindowLongPtrW(dlg, GWLP_USERDATA, (LONG_PTR) &st);

    st.font = CreateFontW(-px(h, 13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                          DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                          CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                          DEFAULT_PITCH, L"Segoe UI");
    st.mono_font = CreateFontW(-px(h, 13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                               DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                               CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                               FIXED_PITCH | FF_MODERN, L"Consolas");
    RECT cr;
    GetClientRect(dlg, &cr);
    int pad = px(h, 12);
    int cw = cr.right - pad * 2;
    DWORD child = WS_CHILD | WS_VISIBLE;

    HWND lbl_list = CreateWindowExW(0, WC_STATIC, L"Saved commands:",
        child, pad, pad, cw, px(h, 18), dlg, NULL, inst, NULL);
    st.list_hwnd = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTBOX, NULL,
        child | LBS_NOTIFY | WS_VSCROLL | WS_TABSTOP,
        pad, pad + px(h, 20), cw, px(h, 110),
        dlg, (HMENU) (INT_PTR) IDC_CMD_LIST, inst, NULL);

    int y_name = pad + px(h, 140);
    HWND lbl_name = CreateWindowExW(0, WC_STATIC, L"Name:",
        child, pad, y_name, cw, px(h, 18), dlg, NULL, inst, NULL);
    st.name_hwnd = CreateWindowExW(WS_EX_CLIENTEDGE, WC_EDIT, NULL,
        child | ES_AUTOHSCROLL | WS_TABSTOP,
        pad, y_name + px(h, 20), cw, px(h, 24),
        dlg, (HMENU) (INT_PTR) IDC_CMD_NAME, inst, NULL);

    int y_cmd = y_name + px(h, 52);
    int btn_y = cr.bottom - pad - px(h, 28);
    int cmd_h = MAX(px(h, 90), btn_y - (y_cmd + px(h, 20)) - px(h, 12));
    HWND lbl_cmd = CreateWindowExW(
        0, WC_STATIC,
        L"Shell command (multi-line; bundled adb is on PATH, %ANDROID_SERIAL% = active device):",
        child, pad, y_cmd, cw, px(h, 18), dlg, NULL, inst, NULL);
    st.text_hwnd = CreateWindowExW(WS_EX_CLIENTEDGE, WC_EDIT, NULL,
        child | ES_MULTILINE | ES_AUTOVSCROLL | ES_AUTOHSCROLL
              | ES_WANTRETURN | WS_VSCROLL | WS_HSCROLL | WS_TABSTOP,
        pad, y_cmd + px(h, 20), cw, cmd_h,
        dlg, (HMENU) (INT_PTR) IDC_CMD_TEXT, inst, NULL);

    int bw = px(h, 76);
    int gap = px(h, 8);
    HWND btn_add = CreateWindowExW(0, WC_BUTTON, L"Add",
        child | BS_PUSHBUTTON | WS_TABSTOP,
        pad, btn_y, bw, px(h, 28),
        dlg, (HMENU) (INT_PTR) IDC_CMD_BTN_ADD, inst, NULL);
    st.btn_save = CreateWindowExW(0, WC_BUTTON, L"Save",
        child | BS_PUSHBUTTON | WS_TABSTOP,
        pad + (bw + gap), btn_y, bw, px(h, 28),
        dlg, (HMENU) (INT_PTR) IDC_CMD_BTN_SAVE, inst, NULL);
    st.btn_del = CreateWindowExW(0, WC_BUTTON, L"Delete",
        child | BS_PUSHBUTTON | WS_TABSTOP,
        pad + (bw + gap) * 2, btn_y, bw, px(h, 28),
        dlg, (HMENU) (INT_PTR) IDC_CMD_BTN_DELETE, inst, NULL);
    st.btn_run = CreateWindowExW(0, WC_BUTTON, L"Run",
        child | BS_PUSHBUTTON | WS_TABSTOP,
        pad + (bw + gap) * 3, btn_y, bw, px(h, 28),
        dlg, (HMENU) (INT_PTR) IDC_CMD_BTN_RUN, inst, NULL);
    HWND btn_close = CreateWindowExW(0, WC_BUTTON, L"Close",
        child | BS_PUSHBUTTON | WS_TABSTOP,
        cr.right - pad - bw, btn_y, bw, px(h, 28),
        dlg, (HMENU) (INT_PTR) IDC_CMD_BTN_CLOSE, inst, NULL);

    HWND ui_all[] = {
        lbl_list, st.list_hwnd, lbl_name, st.name_hwnd, lbl_cmd,
        btn_add, st.btn_save, st.btn_del, st.btn_run, btn_close,
    };
    for (size_t i = 0; i < ARRAY_LEN(ui_all); ++i) {
        SendMessageW(ui_all[i], WM_SETFONT, (WPARAM) st.font, TRUE);
    }
    SendMessageW(st.text_hwnd, WM_SETFONT,
                 (WPARAM) (st.mono_font ? st.mono_font : st.font), TRUE);

    int init_sel = (!add_mode && cmds->count > 0) ? 0 : -1;
    dlg_reload_list(&st, init_sel);
    if (add_mode) {
        SetFocus(st.name_hwnd);
    }

    EnableWindow(h->hwnd, FALSE);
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
        SendMessageW(h->combo_hwnd, CB_ADDSTRING, 0, (LPARAM) L"(No ADB devices)");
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
    SetWindowTextW(h->status_hwnd, connected ? L"Connected"
                                  : connecting ? L"Connecting..." : L"Waiting...");
    const char *name = connected && *h->model ? h->model : h->target;
    wchar_t *wide = sc_str_to_wchars(name);
    if ((connected || connecting) && wide) {
        swprintf(h->tray.szTip, ARRAY_LEN(h->tray.szTip),
                 L"scrcpy-tray \u2014 %ls (%.90ls)",
                 connected ? L"Connected" : L"Connecting", wide);
    } else {
        wcscpy(h->tray.szTip, L"scrcpy-tray \u2014 Waiting");
    }
    free(wide);
    Shell_NotifyIconW(NIM_MODIFY, &h->tray);
}

struct sc_win_host *
sc_win_host_create(const struct scrcpy_options *options) {
    INITCOMMONCONTROLSEX controls = {sizeof(controls), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&controls);
    struct sc_win_host *h = calloc(1, sizeof(*h));
    if (!h) {
        return NULL;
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
        SC_HOST_CLASS, L"scrcpy-tray", style | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 420, 820, NULL, NULL, instance, NULL);
    if (!h->hwnd || !h->activate || !h->shutdown_msg || !h->taskbar) {
        goto fail;
    }
    DWORD light = 1, size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &light, &size);
    h->dark = !light;
    if (h->dark) {
        BOOL dark = TRUE;
        DwmSetWindowAttribute(h->hwnd, 20, &dark, sizeof(dark));
    }
    h->background = CreateSolidBrush(h->dark ? RGB(35,35,37) : RGB(246,246,247));
    typedef UINT (WINAPI *dpi_fn)(HWND);
    dpi_fn get_dpi = (dpi_fn) (void *) GetProcAddress(
        GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    h->dpi = get_dpi ? get_dpi(h->hwnd) : 96;
    RECT work = monitor_rect(h->hwnd, false);
    int w = MIN(px(h, 420), work.right - work.left);
    int ht = MIN(px(h, 820), work.bottom - work.top);
    MoveWindow(h->hwnd, (work.left + work.right - w) / 2,
               (work.top + work.bottom - ht) / 2, w, ht, FALSE);

    DWORD child = WS_VISIBLE | WS_CHILD;
    DWORD pane = child | WS_CLIPSIBLINGS | WS_CLIPCHILDREN;
    h->bar_hwnd = CreateWindowExW(0, BAR_CLASS, NULL, pane, 0, 0, 1, 1,
                                  h->hwnd, NULL, instance, NULL);
    h->canvas_hwnd = CreateWindowExW(0, CANVAS_CLASS, NULL, pane, 0, 0, 1, 1,
                                     h->hwnd, NULL, instance, NULL);
    h->panel_hwnd = CreateWindowExW(0, PANEL_CLASS, NULL,
                                    WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN | WS_VSCROLL,
                                    0, 0, 1, 1, h->hwnd, NULL, instance, NULL);
    h->combo_hwnd = CreateWindowExW(0, WC_COMBOBOX, NULL,
        child | CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
        0, 0, 1, 1, h->bar_hwnd, NULL, instance, NULL);
    h->status_hwnd = CreateWindowExW(0, WC_STATIC, L"Waiting...",
        child | SS_CENTER | SS_CENTERIMAGE, 0, 0, 1, 1, h->bar_hwnd, NULL, instance, NULL);
    h->refresh_hwnd = CreateWindowExW(0, WC_BUTTON, L"\u21bb",
        child | BS_PUSHBUTTON, 0, 0, 1, 1, h->bar_hwnd, NULL, instance, NULL);
    h->toggle_hwnd = CreateWindowExW(0, WC_BUTTON, L"\u00bb",
        child | BS_PUSHBUTTON, 0, 0, 1, 1, h->bar_hwnd, NULL, instance, NULL);

    h->panel_title_hwnd = CreateWindowExW(0, WC_STATIC, L"Commands",
        child | SS_LEFT | SS_CENTERIMAGE, 0, 0, 1, 1, h->panel_hwnd, NULL, instance, NULL);
    h->panel_add_hwnd = CreateWindowExW(0, WC_BUTTON, L"+",
        child | BS_PUSHBUTTON, 0, 0, 1, 1, h->panel_hwnd,
        (HMENU) (INT_PTR) ID_PANEL_ADD, instance, NULL);
    h->panel_edit_hwnd = CreateWindowExW(0, WC_BUTTON, L"Edit",
        child | BS_PUSHBUTTON, 0, 0, 1, 1, h->panel_hwnd,
        (HMENU) (INT_PTR) ID_PANEL_MANAGE, instance, NULL);
    h->panel_empty_hwnd = CreateWindowExW(0, WC_STATIC, L"Click + to add commands",
        child | SS_CENTER, 0, 0, 1, 1, h->panel_hwnd, NULL, instance, NULL);

    if (!h->bar_hwnd || !h->canvas_hwnd || !h->panel_hwnd
            || !h->combo_hwnd || !h->status_hwnd
            || !h->refresh_hwnd || !h->toggle_hwnd
            || !h->panel_title_hwnd || !h->panel_add_hwnd
            || !h->panel_edit_hwnd || !h->panel_empty_hwnd) {
        goto fail;
    }
    SetWindowLongPtrW(h->hwnd, GWLP_USERDATA, (LONG_PTR) h);
    SetWindowLongPtrW(h->bar_hwnd, GWLP_USERDATA, (LONG_PTR) h);
    SetWindowLongPtrW(h->panel_hwnd, GWLP_USERDATA, (LONG_PTR) h);
    set_dpi(h, h->dpi);
    h->tray = (NOTIFYICONDATAW) {
        .cbSize = sizeof(h->tray), .hWnd = h->hwnd, .uID = 1,
        .uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP,
        .uCallbackMessage = TRAY_CALLBACK, .hIcon = icon,
        .szTip = L"scrcpy-tray \u2014 Waiting",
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
    DeleteObject(h->font);
    DeleteObject(h->background);
    free(h->serials);
    free(h);
}
