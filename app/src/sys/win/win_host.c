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
#define CMD_DIALOG_CLASS L"ScrcpyTrayCmdDialog"
enum { MENU_VISIBLE = 1, MENU_RECONNECT, MENU_UPDATE, MENU_EXIT, MENU_DEVICE };
enum { ID_CMD_ADD = 2001, ID_CMD_MANAGE = 2002, ID_CMD_BASE = 2100 };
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
    HWND hwnd, bar_hwnd, canvas_hwnd, combo_hwnd, status_hwnd, refresh_hwnd;
    HMENU menubar, cmd_menu;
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

static int
px(struct sc_win_host *h, int n) {
    return MulDiv(n, h->dpi, 96);
}

static void
layout(struct sc_win_host *h) {
    if (!h->canvas_hwnd || IsIconic(h->hwnd)) {
        return;
    }
    RECT rc;
    GetClientRect(h->hwnd, &rc);
    int w = rc.right;
    int bar = h->fullscreen ? 0 : px(h, 36);
    if (bar) {
        int gap = px(h, 6);
        int button = px(h, 26);
        int status = px(h, 84);
        int combo = MAX(1, w - 4 * gap - status - button);
        MoveWindow(h->bar_hwnd, 0, 0, w, bar, TRUE);
        MoveWindow(h->combo_hwnd, gap, px(h, 6), combo, px(h, 260), TRUE);
        MoveWindow(h->status_hwnd, combo + 2 * gap, 0, status, bar - 1, TRUE);
        MoveWindow(h->refresh_hwnd, w - gap - button, px(h, 5),
                   button, button, TRUE);
    }
    MoveWindow(h->canvas_hwnd, 0, bar, w, MAX(1, rc.bottom - bar), TRUE);
}

static void
set_dpi(struct sc_win_host *h, UINT dpi) {
    h->dpi = dpi;
    HFONT old = h->font;
    h->font = CreateFontW(-px(h, 14), 0, 0, 0, FW_NORMAL, FALSE, FALSE,
                          FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                          CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                          DEFAULT_PITCH, L"Segoe UI");
    HWND controls[] = {h->combo_hwnd, h->status_hwnd, h->refresh_hwnd};
    for (size_t i = 0; i < ARRAY_LEN(controls); ++i) {
        SendMessageW(controls[i], WM_SETFONT, (WPARAM) h->font, TRUE);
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
        case WM_COMMAND: {
            UINT id = LOWORD(wp);
            if (id == ID_CMD_ADD) {
                sc_push_event_with_data(SC_EVENT_UI_MANAGE_ADB_CMDS,
                                        (void *) (uintptr_t) 1);
                return 0;
            }
            if (id == ID_CMD_MANAGE) {
                sc_push_event_with_data(SC_EVENT_UI_MANAGE_ADB_CMDS, NULL);
                return 0;
            }
            if (id >= ID_CMD_BASE && id < ID_CMD_BASE + 1000) {
                sc_push_event_with_data(SC_EVENT_UI_RUN_ADB_CMD,
                                        (void *) (uintptr_t) (id - ID_CMD_BASE));
                return 0;
            }
            break;
        }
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
                info->ptMinTrackSize = (POINT) {px(h, 260), px(h, 150)};
            }
            return 0;
        case WM_SIZING:
            if (!h->fullscreen && h->lock_aspect && h->content_w && h->content_h) {
                RECT *r = (void *) lp;
                RECT outer, client;
                GetWindowRect(hwnd, &outer);
                GetClientRect(hwnd, &client);
                int dx = outer.right - outer.left - client.right;
                int dy = outer.bottom - outer.top - client.bottom + px(h, 36);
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

static RECT
monitor_rect(HWND hwnd, bool full) {
    MONITORINFO mi = {.cbSize = sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
    return full ? mi.rcMonitor : mi.rcWork;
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
    SetMenu(h->hwnd, fullscreen ? NULL : h->menubar);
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
    int dx = outer.right - outer.left - inner.right;
    int dy = outer.bottom - outer.top - inner.bottom + px(h, 36);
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

void
sc_win_host_set_commands(struct sc_win_host *h,
                         const struct sc_custom_adb_cmd_list *cmds,
                         bool device_connected) {
    if (!h || !h->cmd_menu) {
        return;
    }
    while (RemoveMenu(h->cmd_menu, 0, MF_BYPOSITION)) {
    }
    size_t count = cmds ? cmds->count : 0;
    if (count > 1000) {
        count = 1000;
    }
    if (!count) {
        AppendMenuW(h->cmd_menu, MF_STRING | MF_GRAYED, 0,
                    L"(No custom commands)");
    } else {
        UINT flags = MF_STRING | (device_connected ? MF_ENABLED : MF_GRAYED);
        for (size_t i = 0; i < count; ++i) {
            wchar_t *wname = sc_str_to_wchars(cmds->items[i].name);
            if (wname) {
                AppendMenuW(h->cmd_menu, flags, ID_CMD_BASE + (UINT) i, wname);
                free(wname);
            }
        }
    }
    AppendMenuW(h->cmd_menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(h->cmd_menu, MF_STRING, ID_CMD_ADD, L"Add Command...");
    AppendMenuW(h->cmd_menu, MF_STRING, ID_CMD_MANAGE, L"Manage Commands...");
    if (!h->fullscreen) {
        DrawMenuBar(h->hwnd);
    }
}

struct cmd_dlg_state {
    struct sc_win_host *host;
    struct sc_custom_adb_cmd_list *cmds;
    HWND list_hwnd, name_hwnd, text_hwnd;
    HWND btn_save, btn_del, btn_run;
    HFONT font;
    bool device_connected;
    bool modified;
    bool done;
    int run_index;
};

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
set_edit_utf8(HWND hwnd, const char *text) {
    wchar_t *wide = sc_str_to_wchars(text ? text : "");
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
    EnableWindow(st->btn_run, has_sel && st->device_connected);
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
        set_edit_utf8(st->name_hwnd, st->cmds->items[select_idx].name);
        set_edit_utf8(st->text_hwnd, st->cmds->items[select_idx].command);
    } else {
        set_edit_utf8(st->name_hwnd, "");
        set_edit_utf8(st->text_hwnd, "");
    }
    dlg_sync_buttons(st);
}

static bool
dlg_validate_inputs(HWND dlg, const char *name, const char *cmd) {
    if (!name || !*name) {
        MessageBoxW(dlg, L"Please enter a command name.",
                    L"ADB Commands", MB_OK | MB_ICONWARNING);
        return false;
    }
    char **argv = NULL;
    size_t argc = 0;
    if (!sc_adb_cmds_tokenize_args(cmd, &argv, &argc)) {
        MessageBoxW(dlg,
                    L"Invalid ADB command syntax.\n"
                    L"Example: shell input keyevent 26",
                    L"ADB Commands", MB_OK | MB_ICONWARNING);
        return false;
    }
    sc_adb_cmds_free_argv(argv, argc);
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
                    set_edit_utf8(st->name_hwnd, st->cmds->items[sel].name);
                    set_edit_utf8(st->text_hwnd, st->cmds->items[sel].command);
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
                if (sel != LB_ERR && (size_t) sel < st->cmds->count
                        && st->device_connected) {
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
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool
sc_win_host_manage_commands_dialog(struct sc_win_host *h,
                                   struct sc_custom_adb_cmd_list *cmds,
                                   bool add_mode, bool device_connected,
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
        .hbrBackground = (HBRUSH) (COLOR_BTNFACE + 1),
        .lpszClassName = CMD_DIALOG_CLASS,
    };
    RegisterClassExW(&wc);

    int dw = px(h, 460);
    int dh = px(h, 360);
    RECT owner_rc;
    GetWindowRect(h->hwnd, &owner_rc);
    int x = owner_rc.left + ((owner_rc.right - owner_rc.left) - dw) / 2;
    int y = owner_rc.top + ((owner_rc.bottom - owner_rc.top) - dh) / 2;

    HWND dlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME, CMD_DIALOG_CLASS, L"Custom ADB Commands",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        x, y, dw, dh, h->hwnd, NULL, inst, NULL);
    if (!dlg) {
        return false;
    }

    struct cmd_dlg_state st = {
        .host = h,
        .cmds = cmds,
        .device_connected = device_connected,
        .run_index = -1,
    };
    SetWindowLongPtrW(dlg, GWLP_USERDATA, (LONG_PTR) &st);

    st.font = CreateFontW(-px(h, 13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                          DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                          CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                          DEFAULT_PITCH, L"Segoe UI");
    RECT cr;
    GetClientRect(dlg, &cr);
    int pad = px(h, 12);
    int cw = cr.right - pad * 2;
    DWORD child = WS_CHILD | WS_VISIBLE;

    HWND lbl_list = CreateWindowExW(0, WC_STATIC, L"Saved commands:",
        child, pad, pad, cw, px(h, 18), dlg, NULL, inst, NULL);
    st.list_hwnd = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTBOX, NULL,
        child | LBS_NOTIFY | WS_VSCROLL | WS_TABSTOP,
        pad, pad + px(h, 20), cw, px(h, 115),
        dlg, (HMENU) (INT_PTR) IDC_CMD_LIST, inst, NULL);

    int y_name = pad + px(h, 145);
    HWND lbl_name = CreateWindowExW(0, WC_STATIC, L"Name:",
        child, pad, y_name, cw, px(h, 18), dlg, NULL, inst, NULL);
    st.name_hwnd = CreateWindowExW(WS_EX_CLIENTEDGE, WC_EDIT, NULL,
        child | ES_AUTOHSCROLL | WS_TABSTOP,
        pad, y_name + px(h, 20), cw, px(h, 24),
        dlg, (HMENU) (INT_PTR) IDC_CMD_NAME, inst, NULL);

    int y_cmd = y_name + px(h, 52);
    HWND lbl_cmd = CreateWindowExW(
        0, WC_STATIC, L"ADB command (adb -s <device> is prepended):",
        child, pad, y_cmd, cw, px(h, 18), dlg, NULL, inst, NULL);
    st.text_hwnd = CreateWindowExW(WS_EX_CLIENTEDGE, WC_EDIT, NULL,
        child | ES_AUTOHSCROLL | WS_TABSTOP,
        pad, y_cmd + px(h, 20), cw, px(h, 24),
        dlg, (HMENU) (INT_PTR) IDC_CMD_TEXT, inst, NULL);

    int y_btn = cr.bottom - pad - px(h, 28);
    int bw = px(h, 76);
    int gap = px(h, 8);
    HWND btn_add = CreateWindowExW(0, WC_BUTTON, L"Add",
        child | BS_PUSHBUTTON | WS_TABSTOP,
        pad, y_btn, bw, px(h, 28),
        dlg, (HMENU) (INT_PTR) IDC_CMD_BTN_ADD, inst, NULL);
    st.btn_save = CreateWindowExW(0, WC_BUTTON, L"Save",
        child | BS_PUSHBUTTON | WS_TABSTOP,
        pad + (bw + gap), y_btn, bw, px(h, 28),
        dlg, (HMENU) (INT_PTR) IDC_CMD_BTN_SAVE, inst, NULL);
    st.btn_del = CreateWindowExW(0, WC_BUTTON, L"Delete",
        child | BS_PUSHBUTTON | WS_TABSTOP,
        pad + (bw + gap) * 2, y_btn, bw, px(h, 28),
        dlg, (HMENU) (INT_PTR) IDC_CMD_BTN_DELETE, inst, NULL);
    st.btn_run = CreateWindowExW(0, WC_BUTTON, L"Run",
        child | BS_PUSHBUTTON | WS_TABSTOP,
        pad + (bw + gap) * 3, y_btn, bw, px(h, 28),
        dlg, (HMENU) (INT_PTR) IDC_CMD_BTN_RUN, inst, NULL);
    HWND btn_close = CreateWindowExW(0, WC_BUTTON, L"Close",
        child | BS_PUSHBUTTON | WS_TABSTOP,
        cr.right - pad - bw, y_btn, bw, px(h, 28),
        dlg, (HMENU) (INT_PTR) IDC_CMD_BTN_CLOSE, inst, NULL);

    HWND all[] = {
        lbl_list, st.list_hwnd, lbl_name, st.name_hwnd, lbl_cmd, st.text_hwnd,
        btn_add, st.btn_save, st.btn_del, st.btn_run, btn_close,
    };
    for (size_t i = 0; i < ARRAY_LEN(all); ++i) {
        SendMessageW(all[i], WM_SETFONT, (WPARAM) st.font, TRUE);
    }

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
        if (!IsDialogMessageW(dlg, &msg)) {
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
    h->menubar = CreateMenu();
    h->cmd_menu = CreatePopupMenu();
    if (!h->menubar || !h->cmd_menu) {
        goto fail;
    }
    AppendMenuW(h->menubar, MF_POPUP, (UINT_PTR) h->cmd_menu, L"&ADB Commands");
    SetMenu(h->hwnd, h->menubar);
    sc_win_host_set_commands(h, NULL, false);

    h->bar_hwnd = CreateWindowExW(0, BAR_CLASS, NULL, pane, 0, 0, 1, 1,
                                  h->hwnd, NULL, instance, NULL);
    h->canvas_hwnd = CreateWindowExW(0, CANVAS_CLASS, NULL, pane, 0, 0, 1, 1,
                                     h->hwnd, NULL, instance, NULL);
    h->combo_hwnd = CreateWindowExW(0, WC_COMBOBOX, NULL,
        child | CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
        0, 0, 1, 1, h->bar_hwnd, NULL, instance, NULL);
    h->status_hwnd = CreateWindowExW(0, WC_STATIC, L"Waiting...",
        child | SS_CENTER | SS_CENTERIMAGE, 0, 0, 1, 1, h->bar_hwnd, NULL, instance, NULL);
    h->refresh_hwnd = CreateWindowExW(0, WC_BUTTON, L"\u21bb",
        child | BS_PUSHBUTTON, 0, 0, 1, 1, h->bar_hwnd, NULL, instance, NULL);
    if (!h->bar_hwnd || !h->canvas_hwnd || !h->combo_hwnd
            || !h->status_hwnd || !h->refresh_hwnd) {
        goto fail;
    }
    SetWindowLongPtrW(h->hwnd, GWLP_USERDATA, (LONG_PTR) h);
    SetWindowLongPtrW(h->bar_hwnd, GWLP_USERDATA, (LONG_PTR) h);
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
    if (h->fullscreen && h->menubar) {
        DestroyMenu(h->menubar);
        h->menubar = NULL;
        h->cmd_menu = NULL;
    }
    if (h->hwnd) {
        DestroyWindow(h->hwnd);
    }
    DeleteObject(h->font);
    DeleteObject(h->background);
    free(h->serials);
    free(h);
}
