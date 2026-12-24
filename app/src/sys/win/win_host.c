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
enum { MENU_VISIBLE = 1, MENU_RECONNECT, MENU_UPDATE, MENU_EXIT, MENU_DEVICE };

struct sc_win_host {
    HWND hwnd, bar_hwnd, canvas_hwnd, combo_hwnd, status_hwnd, refresh_hwnd;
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
    SetWindowLongPtrW(h->hwnd, GWL_STYLE, style);
    SetWindowPos(h->hwnd, NULL, r.left, r.top, r.right - r.left,
                 r.bottom - r.top, SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE);
    layout(h);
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
    if (h->hwnd) {
        DestroyWindow(h->hwnd);
    }
    DeleteObject(h->font);
    DeleteObject(h->background);
    free(h->serials);
    free(h);
}
