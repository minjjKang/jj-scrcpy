#include "app_tray.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sys/win/adb_commands.h"
#include "sys/win/canvas.h"
#include "sys/win/ui_settings.h"
#include "sys/win/updater.h"
#include "sys/win/win_host.h"
#include "sys/win/terminal.h"
#include "adb/adb.h"
#include "events.h"
#include "multi_window.h"
#include "screen.h"
#include "sdl_hints.h"
#include "session_retirement.h"
#include "util/log.h"
#include "util/str.h"

#ifndef SCRCPY_TRAY_VERSION
# define SCRCPY_TRAY_VERSION "1.0.0"
#endif

#define SC_MAX_WINDOWS 16

struct sc_tray_window {
    uint32_t id;
    SDL_WindowID sdl_window_id;
    struct sc_win_host *host;
    struct sc_screen screen;
    struct sc_reconnect_fsm fsm;
    struct sc_session *session;
    size_t active_cmds;
    bool closing;
    bool audio_ref;
    bool gamepad_ref;
};

struct sc_tray_app {
    const struct scrcpy_options *opts;
    struct sc_win_tray *tray;
    struct sc_adb_tracker *tracker;
    struct sc_adb_device_list devices;
    struct sc_session_retirement retirement;
    struct sc_ui_settings ui_settings;
    struct sc_tray_window **windows;
    size_t window_count;
    uint32_t next_window_id;
    uint32_t focused_window_id;
    unsigned audio_active_count;
    unsigned gamepad_active_count;
    bool exiting;
    bool has_pending_update;
    bool update_downloading;
    struct sc_update_info pending_update;
    struct sc_custom_adb_cmd_list adb_cmds;
};

static struct sc_tray_window *
find_window_by_id(struct sc_tray_app *app, uint32_t id) {
    if (!id) {
        return NULL;
    }
    for (size_t i = 0; i < app->window_count; ++i) {
        if (app->windows[i]->id == id) {
            return app->windows[i];
        }
    }
    return NULL;
}

static struct sc_tray_window *
find_window_by_sdl_id(struct sc_tray_app *app, SDL_WindowID sdl_id) {
    if (!sdl_id) {
        return NULL;
    }
    for (size_t i = 0; i < app->window_count; ++i) {
        if (app->windows[i]->sdl_window_id == sdl_id) {
            return app->windows[i];
        }
    }
    return NULL;
}

static struct sc_tray_window *
get_primary_window(struct sc_tray_app *app) {
    struct sc_tray_window *w = find_window_by_id(app, app->focused_window_id);
    if (w && !w->closing) {
        return w;
    }
    for (size_t i = 0; i < app->window_count; ++i) {
        if (!app->windows[i]->closing) {
            return app->windows[i];
        }
    }
    return app->window_count ? app->windows[0] : NULL;
}

static size_t
count_open_windows(const struct sc_tray_app *app) {
    size_t n = 0;
    for (size_t i = 0; i < app->window_count; ++i) {
        if (!app->windows[i]->closing) {
            ++n;
        }
    }
    return n;
}

static HWND
dialog_owner(struct sc_tray_app *app) {
    struct sc_tray_window *w = get_primary_window(app);
    return w && w->host ? sc_win_host_get_hwnd(w->host) : NULL;
}

static void
show_msg(struct sc_tray_app *app, const char *text, UINT flags) {
    wchar_t *wtext = sc_str_to_wchars(text);
    if (wtext) {
        MessageBoxW(dialog_owner(app), wtext, L"jj-scrcpy", flags);
        free(wtext);
    }
}

static void
sync_command_panel_all(struct sc_tray_app *app) {
    for (size_t i = 0; i < app->window_count; ++i) {
        if (!app->windows[i]->closing && app->windows[i]->host) {
            sc_win_host_set_commands(app->windows[i]->host, &app->adb_cmds);
        }
    }
}

static void
save_ui_settings(struct sc_tray_app *app, struct sc_tray_window *source) {
    struct sc_tray_window *w = source ? source : get_primary_window(app);
    if (!w || !w->host) {
        return;
    }
    sc_win_host_get_settings(w->host, &app->ui_settings);
    sc_ui_settings_save(&app->ui_settings);
}

static void
flatten_snippet(char *dst, size_t dst_size, const char *src) {
    if (!dst || !dst_size) {
        return;
    }
    dst[0] = '\0';
    if (!src) {
        return;
    }
    size_t n = 0;
    bool prev_space = true;
    for (const char *p = src; *p && n + 1 < dst_size; ++p) {
        char ch = *p;
        if (ch == '\r' || ch == '\n' || ch == '\t' || ch == ' ') {
            if (!prev_space && n + 1 < dst_size) {
                dst[n++] = ' ';
                prev_space = true;
            }
        } else {
            dst[n++] = ch;
            prev_space = false;
        }
    }
    while (n > 0 && dst[n - 1] == ' ') {
        --n;
    }
    dst[n] = '\0';
}

static void
run_custom_command(struct sc_tray_app *app, struct sc_tray_window *w,
                   size_t index) {
    if (!w || index >= app->adb_cmds.count) {
        return;
    }
    const struct sc_custom_adb_cmd *cmd = &app->adb_cmds.items[index];
    if (cmd->kind == SC_CMD_KIND_SEPARATOR
            || !sc_adb_cmd_enabled(cmd->options, w->fsm.online, w->fsm.rooted)) {
        return;
    }
    if (cmd->options & SC_CMD_DOUBLE_CHECK) {
        char prompt[320];
        snprintf(prompt, sizeof(prompt), "Run command '%s'?", cmd->name);
        wchar_t *wide = sc_str_to_wchars(prompt);
        if (!wide) {
            return;
        }
        int answer = MessageBoxW(sc_win_host_get_hwnd(w->host), wide,
                                 L"Confirm Command",
                                 MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2);
        free(wide);
        if (answer != IDYES) {
            return;
        }
    }
    const char *serial = (w->fsm.online && *w->fsm.target_serial)
                       ? w->fsm.target_serial : NULL;
    char status[256];
    struct sc_terminal *terminal = sc_win_host_terminal(w->host);
    if (cmd->target != SC_TARGET_CMD || !strchr(cmd->command, '\n')) {
        bool sent = sc_terminal_send(terminal, cmd->target, cmd->command);
        snprintf(status, sizeof(status), "%s: %s",
                 sent ? "Sent" : "Could not send", cmd->name);
        sc_win_host_set_status_bar(w->host, status, !sent);
        return;
    }
    // Preserve batch file syntax for existing multi-line CMD shortcuts.
    sc_terminal_batch(terminal, cmd->command, true);
    if (!sc_adb_cmds_run_async(w->id, serial, cmd->name, cmd->command)) {
        snprintf(status, sizeof(status),
                 "Too many commands running (max 32): %s", cmd->name);
        sc_win_host_set_status_bar(w->host, status, true);
        return;
    }
    ++w->active_cmds;
    if (w->active_cmds > 1) {
        snprintf(status, sizeof(status), "Running (%zu active): %s...",
                 w->active_cmds, cmd->name);
    } else {
        snprintf(status, sizeof(status), "Running: %s...", cmd->name);
    }
    sc_win_host_set_status_bar(w->host, status, false);
}

static void
confirm_and_download_update(struct sc_tray_app *app) {
    if (!app->has_pending_update || app->update_downloading) {
        return;
    }
    char msg[256];
    snprintf(msg, sizeof(msg),
             "Version v%s is available (current: v%s).\n\n"
             "Download and install now?",
             app->pending_update.version, SCRCPY_TRAY_VERSION);
    wchar_t *wmsg = sc_str_to_wchars(msg);
    if (!wmsg) {
        return;
    }
    int ans = MessageBoxW(dialog_owner(app), wmsg, L"jj-scrcpy Update",
                          MB_YESNO | MB_ICONINFORMATION);
    free(wmsg);
    if (ans == IDYES) {
        if (sc_updater_download_async(&app->pending_update)) {
            app->update_downloading = true;
            sc_win_tray_set_update_state(app->tray, true, true,
                                         app->pending_update.version);
            sc_win_tray_notify(app->tray, "jj-scrcpy Update",
                               "Downloading update in background...");
        } else {
            show_msg(app, "An update operation is already in progress.",
                     MB_OK | MB_ICONINFORMATION);
        }
    }
}

static void
collect_used_serials(const struct sc_tray_app *app,
                     const struct sc_tray_window *exclude,
                     const char **out, size_t *out_count) {
    size_t n = 0;
    for (size_t i = 0; i < app->window_count; ++i) {
        const struct sc_tray_window *w = app->windows[i];
        if (w == exclude || w->closing || !*w->fsm.target_serial) {
            continue;
        }
        out[n++] = w->fsm.target_serial;
    }
    *out_count = n;
}

static size_t
build_window_info(struct sc_tray_app *app, struct sc_mw_window_info *out) {
    for (size_t i = 0; i < app->window_count; ++i) {
        struct sc_tray_window *w = app->windows[i];
        out[i] = (struct sc_mw_window_info) {
            .id = w->id,
            .serial = w->fsm.target_serial,
            .visible = sc_win_host_is_visible(w->host),
            .closing = w->closing,
        };
    }
    return app->window_count;
}

static void
release_audio_ref(struct sc_tray_app *app, struct sc_tray_window *w) {
    if (w->audio_ref) {
        w->audio_ref = false;
        if (app->audio_active_count > 0 && --app->audio_active_count == 0
                && SDL_WasInit(SDL_INIT_AUDIO)) {
            SDL_QuitSubSystem(SDL_INIT_AUDIO);
        }
    }
}

static void
release_gamepad_ref(struct sc_tray_app *app, struct sc_tray_window *w) {
    if (w->gamepad_ref) {
        w->gamepad_ref = false;
        if (app->gamepad_active_count > 0 && --app->gamepad_active_count == 0
                && SDL_WasInit(SDL_INIT_GAMEPAD)) {
            SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
        }
    }
}

static void
trim_memory_if_idle(const struct sc_tray_app *app) {
    for (size_t i = 0; i < app->window_count; ++i) {
        const struct sc_tray_window *w = app->windows[i];
        if (w->fsm.state == SC_FSM_STREAMING
                || w->fsm.state == SC_FSM_CONNECTING) {
            return;
        }
    }
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T) -1, (SIZE_T) -1);
}

static void
show_window(struct sc_tray_window *w) {
    if (!w || w->closing) {
        return;
    }
    sc_reconnect_fsm_show_from_tray(&w->fsm);
    sc_win_host_visible(w->host, true);
}

static void
show_all_windows(struct sc_tray_app *app) {
    for (size_t i = 0; i < app->window_count; ++i) {
        show_window(app->windows[i]);
    }
}

static void
hide_all_windows(struct sc_tray_app *app) {
    bool any_hidden = false;
    for (size_t i = 0; i < app->window_count; ++i) {
        struct sc_tray_window *w = app->windows[i];
        if (w->closing) {
            continue;
        }
        sc_reconnect_fsm_hide_to_tray(&w->fsm);
        sc_win_host_visible(w->host, false);
        if (w->fsm.state == SC_FSM_HIDDEN_IN_TRAY) {
            any_hidden = true;
        }
    }
    if (any_hidden) {
        trim_memory_if_idle(app);
    }
}

static void
request_exit_all(struct sc_tray_app *app) {
    if (!app->exiting) {
        save_ui_settings(app, NULL);
        app->exiting = true;
    }
    for (size_t i = 0; i < app->window_count; ++i) {
        app->windows[i]->closing = true;
        sc_reconnect_fsm_request_exit(&app->windows[i]->fsm);
    }
}

static void
close_or_hide_window(struct sc_tray_app *app, struct sc_tray_window *w) {
    if (!w || w->closing) {
        return;
    }
    size_t open_count = count_open_windows(app);
    if (sc_mw_close_action(open_count) == SC_MW_CLOSE_DESTROY_WINDOW) {
        w->closing = true;
        sc_win_host_visible(w->host, false);
        sc_reconnect_fsm_request_exit(&w->fsm);
    } else {
        sc_reconnect_fsm_hide_to_tray(&w->fsm);
        sc_win_host_visible(w->host, false);
        if (w->fsm.state == SC_FSM_HIDDEN_IN_TRAY) {
            trim_memory_if_idle(app);
        }
    }
}

static struct sc_tray_window *
open_window(struct sc_tray_app *app, const char *serial,
            struct sc_tray_window *anchor_win, bool start_in_tray,
            bool use_cli_filters) {
    if (app->exiting) {
        return NULL;
    }
    if (app->window_count >= SC_MAX_WINDOWS) {
        show_msg(app, "Maximum number of windows reached (16).",
                 MB_OK | MB_ICONWARNING);
        return NULL;
    }
    struct sc_tray_window *w = calloc(1, sizeof(*w));
    if (!w) {
        return NULL;
    }
    w->id = ++app->next_window_id;
    sc_reconnect_fsm_init(&w->fsm);

    RECT anchor_rect;
    const RECT *anchor = NULL;
    if (anchor_win && anchor_win->host
            && sc_win_host_get_rect(anchor_win->host, &anchor_rect)) {
        anchor = &anchor_rect;
    }

    w->host = sc_win_host_create(w->id, app->opts, &app->ui_settings, anchor);
    if (!w->host) {
        LOGE("Windows host initialization failed: %lu", GetLastError());
        free(w);
        return NULL;
    }
    bool has_cli_size = app->opts->window_width > 0
                     || app->opts->window_height > 0;
    struct sc_screen_params params = {
        .native_hwnd = sc_win_host_get_canvas_hwnd(w->host),
        .host_resize_cb = sc_win_host_resize,
        .host_aspect_cb = sc_win_host_set_aspect,
        .host_fullscreen_cb = sc_win_host_fullscreen,
        .host_title_cb = sc_win_host_title,
        .host_userdata = w->host,
        .window_title = "jj-scrcpy",
        .video = true,
        .render_fit = app->opts->render_fit,
        .hwdec_mode = app->opts->hwdec_mode,
        .shortcut_mods = app->opts->shortcut_mods,
        .preserve_initial_size = app->ui_settings.has_window_size && !has_cli_size,
    };
    if (!sc_screen_init(&w->screen, &params)) {
        sc_win_host_destroy(w->host);
        free(w);
        return NULL;
    }
    w->sdl_window_id = w->screen.window_id;

    struct sc_tray_window **next =
        realloc(app->windows, (app->window_count + 1) * sizeof(*next));
    if (next) {
        app->windows = next;
    }
    if (!next || !sc_canvas_attach(params.native_hwnd, w->screen.window)) {
        LOGE("Could not register mirroring window");
        sc_screen_interrupt(&w->screen);
        sc_screen_join(&w->screen);
        sc_screen_destroy(&w->screen);
        sc_win_host_destroy(w->host);
        free(w);
        return NULL;
    }
    app->windows[app->window_count++] = w;

    if (serial && *serial) {
        sc_reconnect_fsm_select_device(&w->fsm, serial, &app->devices);
    } else if (app->devices.count > 0) {
        const char *used[SC_MAX_WINDOWS];
        size_t used_count = 0;
        collect_used_serials(app, w, used, &used_count);
        const char *pick = sc_mw_pick_unclaimed_device(
            &app->devices, used, used_count,
            use_cli_filters && app->opts->select_usb,
            use_cli_filters && app->opts->select_tcpip);
        if (pick) {
            sc_reconnect_fsm_select_device(&w->fsm, pick, &app->devices);
        }
    }

    if (start_in_tray) {
        sc_reconnect_fsm_hide_to_tray(&w->fsm);
    }

    sc_win_host_set_status_bar(w->host, "Ready", false);
    sc_screen_set_waiting_view(&w->screen, SC_VIEW_IDLE);
    sc_win_host_set_commands(w->host, &app->adb_cmds);
    sc_win_host_update(w->host, &app->devices, &w->fsm);

    if (!w->fsm.hidden_in_tray) {
        sc_win_host_visible(w->host, true);
        app->focused_window_id = w->id;
    }
    return w;
}

static void
destroy_window_at(struct sc_tray_app *app, size_t index) {
    struct sc_tray_window *w = app->windows[index];
    if (app->focused_window_id == w->id) {
        app->focused_window_id = 0;
    }
    release_gamepad_ref(app, w);
    release_audio_ref(app, w);
    sc_canvas_detach(sc_win_host_get_canvas_hwnd(w->host));
    sc_screen_interrupt(&w->screen);
    sc_screen_join(&w->screen);
    sc_screen_destroy(&w->screen);
    sc_win_host_destroy(w->host);
    free(w);

    for (size_t i = index + 1; i < app->window_count; ++i) {
        app->windows[i - 1] = app->windows[i];
    }
    --app->window_count;
}

static void
update_devices(struct sc_tray_app *app, struct sc_adb_device_list *snapshot) {
    sc_adb_device_list_destroy(&app->devices);
    app->devices = *snapshot;
    free(snapshot);

    const struct scrcpy_options *o = app->opts;
    struct sc_adb_device_list empty = {0};

    // Pass 1: update windows that already have a target serial.
    for (size_t i = 0; i < app->window_count; ++i) {
        struct sc_tray_window *w = app->windows[i];
        if (!w->closing && *w->fsm.target_serial) {
            bool failed = w->fsm.root_failed;
            sc_reconnect_fsm_devices_updated(&w->fsm, &app->devices);
            if (failed && !w->fsm.online) {
                sc_screen_set_waiting_view(&w->screen, SC_VIEW_IDLE);
            }
        }
    }

    // Pass 2: assign unclaimed online devices to unassigned windows.
    for (size_t i = 0; i < app->window_count; ++i) {
        struct sc_tray_window *w = app->windows[i];
        if (w->closing || *w->fsm.target_serial) {
            continue;
        }
        const char *used[SC_MAX_WINDOWS];
        size_t used_count = 0;
        collect_used_serials(app, w, used, &used_count);
        bool use_filters = (app->window_count == 1)
                        && (o->select_usb || o->select_tcpip);
        const char *pick = sc_mw_pick_unclaimed_device(
            &app->devices, used, used_count,
            use_filters && o->select_usb,
            use_filters && o->select_tcpip);
        if (pick) {
            sc_reconnect_fsm_select_device(&w->fsm, pick, &app->devices);
        } else {
            // Keep target_serial empty without auto-selecting a claimed device.
            sc_reconnect_fsm_devices_updated(&w->fsm, &empty);
        }
    }
}

static void
update_all_ui(struct sc_tray_app *app) {
    const char *active_serials[SC_MAX_WINDOWS];
    size_t active_count = 0;
    size_t open_count = 0;
    size_t visible_count = 0;
    size_t connected_count = 0;
    size_t connecting_count = 0;
    const char *single_name = NULL;

    for (size_t i = 0; i < app->window_count; ++i) {
        struct sc_tray_window *w = app->windows[i];
        if (w->closing) {
            continue;
        }
        ++open_count;
        sc_win_host_update(w->host, &app->devices, &w->fsm);
        if (sc_win_host_is_visible(w->host)) {
            ++visible_count;
        }
        if (*w->fsm.target_serial) {
            active_serials[active_count++] = w->fsm.target_serial;
        }
        if (w->fsm.state == SC_FSM_STREAMING) {
            ++connected_count;
            single_name = w->fsm.target_serial;
            for (size_t j = 0; j < app->devices.count; ++j) {
                if (strcmp(app->devices.items[j].serial,
                           w->fsm.target_serial) == 0
                        && *app->devices.items[j].model) {
                    single_name = app->devices.items[j].model;
                    break;
                }
            }
        } else if (w->fsm.state == SC_FSM_CONNECTING) {
            ++connecting_count;
            if (!connected_count) {
                single_name = w->fsm.target_serial;
            }
        }
    }

    sc_win_tray_update(app->tray, &app->devices, active_serials, active_count,
                       open_count, visible_count, connected_count,
                       connecting_count, single_name);
}

static void
apply_route(struct sc_tray_app *app, struct sc_mw_route route,
            const char *serial, struct sc_tray_window *anchor) {
    switch (route.action) {
        case SC_MW_ROUTE_SHOW_ALL:
            show_all_windows(app);
            break;
        case SC_MW_ROUTE_FOCUS_WINDOW: {
            struct sc_tray_window *target =
                find_window_by_id(app, route.target_window_id);
            show_window(target);
            if (target) {
                app->focused_window_id = target->id;
            }
            break;
        }
        case SC_MW_ROUTE_REUSE_WINDOW: {
            struct sc_tray_window *target =
                find_window_by_id(app, route.target_window_id);
            if (target && serial && *serial) {
                sc_reconnect_fsm_select_device(&target->fsm, serial,
                                               &app->devices);
            }
            show_window(target);
            if (target) {
                app->focused_window_id = target->id;
            }
            break;
        }
        case SC_MW_ROUTE_NEW_WINDOW:
            open_window(app, serial, anchor ? anchor : get_primary_window(app),
                        false, false);
            break;
    }
}

static SDL_WindowID
event_sdl_window_id(const SDL_Event *event) {
    if (event->type == SC_EVENT_OPEN_WINDOW
            || event->type == SC_EVENT_NEW_FRAME) {
        return event->user.windowID;
    }
    if (event->type >= SDL_EVENT_WINDOW_FIRST
            && event->type <= SDL_EVENT_WINDOW_LAST) {
        return event->window.windowID;
    }
    switch (event->type) {
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
            return event->key.windowID;
        case SDL_EVENT_TEXT_INPUT:
        case SDL_EVENT_TEXT_EDITING:
            return event->text.windowID;
        case SDL_EVENT_MOUSE_MOTION:
            return event->motion.windowID;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            return event->button.windowID;
        case SDL_EVENT_MOUSE_WHEEL:
            return event->wheel.windowID;
        case SDL_EVENT_FINGER_DOWN:
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_MOTION:
            return event->tfinger.windowID;
        case SDL_EVENT_DROP_FILE:
            return event->drop.windowID;
        default:
            return 0;
    }
}

static void
update_waiting_view(struct sc_tray_window *w) {
    enum sc_waiting_view view = w->fsm.root_failed ? SC_VIEW_ROOT_FAILED
                              : w->fsm.rooting ? SC_VIEW_ROOTING
                              : w->fsm.state == SC_FSM_CONNECTING
                                ? SC_VIEW_CONNECTING : SC_VIEW_IDLE;
    sc_screen_set_waiting_view(&w->screen, view);
}

static bool
handle_event(struct sc_tray_app *app, SDL_Event *event) {
    SDL_Event input;
    char text[5];
    if (event->type == SC_EVENT_CANVAS_CHAR) {
        *SDL_UCS4ToUTF8(event->user.code, text) = '\0';
        input = (SDL_Event) {.text = {
            .type = SDL_EVENT_TEXT_INPUT,
            .windowID = event->user.windowID,
            .text = text,
        }};
        event = &input;
    }
    uint32_t win_id = event->type >= SDL_EVENT_USER ? event->user.windowID : 0;
    uint64_t gen = event->type >= SDL_EVENT_USER
                 ? (uintptr_t) event->user.data1 : 0;
    switch (event->type) {
        case SC_EVENT_ADB_DEVICES_UPDATED:
            update_devices(app, event->user.data1);
            break;
        case SC_EVENT_UI_APPEARANCE_CHANGED: {
            struct sc_tray_window *w = find_window_by_id(app, win_id);
            if (w && !w->closing) {
                sc_screen_set_waiting_view(&w->screen, w->screen.waiting_view);
            }
            return false;
        }
        case SC_EVENT_UI_SELECT_DEVICE: {
            char *serial = event->user.data1;
            struct sc_tray_window *w = find_window_by_id(app, win_id);
            if (w && !w->closing
                    && sc_reconnect_fsm_select_device(&w->fsm, serial,
                                                      &app->devices)) {
                show_window(w);
                app->focused_window_id = w->id;
            }
            free(serial);
            break;
        }
        case SC_EVENT_UI_NEW_WINDOW: {
            char *serial = event->user.data1;
            struct sc_tray_window *anchor = find_window_by_id(app, win_id);
            if (!anchor) {
                anchor = get_primary_window(app);
            }
            open_window(app, serial, anchor, false, false);
            free(serial);
            break;
        }
        case SC_EVENT_UI_IPC_LAUNCH: {
            char *serial = event->user.data1;
            struct sc_mw_window_info info[SC_MAX_WINDOWS];
            size_t count = build_window_info(app, info);
            struct sc_mw_route route =
                sc_mw_route_ipc_launch(info, count, serial);
            apply_route(app, route, serial, get_primary_window(app));
            free(serial);
            break;
        }
        case SC_EVENT_UI_TRAY_SELECT_DEVICE: {
            char *serial = event->user.data1;
            struct sc_mw_window_info info[SC_MAX_WINDOWS];
            size_t count = build_window_info(app, info);
            struct sc_mw_route route =
                sc_mw_route_tray_device(info, count, serial);
            apply_route(app, route, serial, get_primary_window(app));
            free(serial);
            break;
        }
        case SC_EVENT_UI_TOGGLE_AUTO_ROOT: {
            struct sc_tray_window *w = find_window_by_id(app, win_id);
            if (w && !w->closing) {
                w->fsm.auto_root = !w->fsm.auto_root;
                if (w->fsm.auto_root || w->fsm.state != SC_FSM_STREAMING) {
                    sc_reconnect_fsm_reconnect_now(&w->fsm);
                }
            }
            break;
        }
        case SC_EVENT_SESSION_ROOT_VERIFIED:
        case SC_EVENT_SESSION_ROOTING:
        case SC_EVENT_SESSION_ROOT_FAILED: {
            struct sc_tray_window *w = find_window_by_id(app, win_id);
            if (w && w->fsm.state == SC_FSM_CONNECTING
                    && gen == w->fsm.active_generation) {
                if (event->type == SC_EVENT_SESSION_ROOT_VERIFIED) {
                    w->fsm.rooted = true;
                } else if (event->type == SC_EVENT_SESSION_ROOTING) {
                    w->fsm.rooting = true;
                    update_waiting_view(w);
                } else {
                    sc_reconnect_fsm_root_failed(&w->fsm, gen);
                }
            }
            break;
        }
        case SC_EVENT_UI_RECONNECT: {
            struct sc_tray_window *w = find_window_by_id(app, win_id);
            sc_adb_tracker_refresh(app->tracker);
            if (w && !w->closing) {
                sc_reconnect_fsm_reconnect_now(&w->fsm);
            }
            break;
        }
        case SC_EVENT_UI_RECONNECT_ALL:
            sc_adb_tracker_refresh(app->tracker);
            for (size_t i = 0; i < app->window_count; ++i) {
                struct sc_tray_window *w = app->windows[i];
                if (!w->closing) {
                    show_window(w);
                    sc_reconnect_fsm_reconnect_now(&w->fsm);
                }
            }
            break;
        case SC_EVENT_UI_CLOSE_WINDOW: {
            struct sc_tray_window *w = find_window_by_id(app, win_id);
            close_or_hide_window(app, w);
            break;
        }
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED: {
            struct sc_tray_window *w =
                find_window_by_sdl_id(app, event->window.windowID);
            close_or_hide_window(app, w);
            break;
        }
        case SC_EVENT_UI_HIDE_TO_TRAY:
            hide_all_windows(app);
            break;
        case SC_EVENT_UI_SHOW_FROM_TRAY:
            show_all_windows(app);
            break;
        case SC_EVENT_UI_EXIT:
            if (gen && win_id) {
                struct sc_tray_window *w = find_window_by_id(app, win_id);
                if (w && gen == w->fsm.active_generation) {
                    if (count_open_windows(app) > 1) {
                        close_or_hide_window(app, w);
                    } else {
                        request_exit_all(app);
                    }
                }
            } else {
                request_exit_all(app);
            }
            break;
        case SDL_EVENT_QUIT:
            request_exit_all(app);
            break;
        case SC_EVENT_UI_RUN_ADB_CMD: {
            struct sc_tray_window *w = find_window_by_id(app, win_id);
            run_custom_command(app, w, (size_t) (uintptr_t) event->user.data1);
            return false;
        }
        case SC_EVENT_UI_ADD_ADB_CMD:
        case SC_EVENT_UI_EDIT_ADB_CMD: {
            struct sc_tray_window *w = find_window_by_id(app, win_id);
            if (!w || w->closing) {
                return false;
            }
            bool adding = event->type == SC_EVENT_UI_ADD_ADB_CMD;
            uintptr_t arg = (uintptr_t) event->user.data1;
            int index = adding ? -1 : (int) arg;
            enum sc_cmd_pin pin = adding ? (enum sc_cmd_pin) arg : SC_CMD_PIN_NONE;
            if (sc_win_host_edit_command(w->host, &app->adb_cmds, index, pin)) {
                sync_command_panel_all(app);
                if (!sc_adb_cmds_save(&app->adb_cmds)) {
                    sc_win_host_set_status_bar(w->host,
                                               "Could not save commands", true);
                }
            }
            return false;
        }
        case SC_EVENT_UI_MOVE_ADB_CMD: {
            struct sc_tray_window *w = find_window_by_id(app, win_id);
            uintptr_t packed = (uintptr_t) event->user.data1;
            size_t from = HIWORD(packed);
            size_t slot = LOWORD(packed) >> 2;
            enum sc_cmd_pin pin = (enum sc_cmd_pin) (packed & 3u);
            if (sc_adb_cmds_reorder(&app->adb_cmds, from, slot, pin)) {
                sync_command_panel_all(app);
                if (!sc_adb_cmds_save(&app->adb_cmds) && w && !w->closing) {
                    sc_win_host_set_status_bar(w->host,
                                               "Could not save command order",
                                               true);
                }
            }
            return false;
        }
        case SC_EVENT_UI_DELETE_ADB_CMD: {
            struct sc_tray_window *w = find_window_by_id(app, win_id);
            size_t idx = (size_t) (uintptr_t) event->user.data1;
            if (!w || w->closing || idx >= app->adb_cmds.count) {
                return false;
            }
            const struct sc_custom_adb_cmd *it = &app->adb_cmds.items[idx];
            bool separator = it->kind == SC_CMD_KIND_SEPARATOR;
            bool do_delete = separator;
            if (!do_delete) {
                char msg[256];
                snprintf(msg, sizeof(msg), "Delete command '%s'?", it->name);
                wchar_t *wmsg = sc_str_to_wchars(msg);
                if (wmsg) {
                    int ans = MessageBoxW(sc_win_host_get_hwnd(w->host), wmsg,
                                          L"Delete Command",
                                          MB_YESNO | MB_ICONQUESTION);
                    free(wmsg);
                    do_delete = (ans == IDYES);
                }
            }
            if (do_delete && sc_adb_cmds_remove(&app->adb_cmds, idx)) {
                sc_adb_cmds_save(&app->adb_cmds);
                sync_command_panel_all(app);
                sc_win_host_set_status_bar(w->host,
                                           separator
                                               ? "Separator removed"
                                               : "Command deleted",
                                           false);
            }
            return false;
        }
        case SC_EVENT_UI_PIN_ADB_CMD: {
            uintptr_t packed = (uintptr_t) event->user.data1;
            size_t idx = packed >> 2;
            enum sc_cmd_pin pin = (enum sc_cmd_pin) (packed & 3u);
            if (sc_adb_cmds_set_pin(&app->adb_cmds, idx, pin)) {
                sc_adb_cmds_save(&app->adb_cmds);
                sync_command_panel_all(app);
            }
            return false;
        }
        case SC_EVENT_UI_ADD_ADB_SEP: {
            struct sc_tray_window *w = find_window_by_id(app, win_id);
            uintptr_t packed = (uintptr_t) event->user.data1;
            size_t insert_at = packed >> 2;
            enum sc_cmd_pin pin = (enum sc_cmd_pin) (packed & 3u);
            if (sc_adb_cmds_insert_separator(&app->adb_cmds, insert_at, pin)) {
                sc_adb_cmds_save(&app->adb_cmds);
                sync_command_panel_all(app);
                if (w && !w->closing) {
                    sc_win_host_set_status_bar(w->host, "Separator added",
                                               false);
                }
            }
            return false;
        }
        case SC_EVENT_UI_SETTINGS_CHANGED:
            save_ui_settings(app, find_window_by_id(app, win_id));
            return false;
        case SC_EVENT_ADB_CMD_FINISHED: {
            struct sc_adb_cmd_result *res = event->user.data1;
            if (!res) {
                return false;
            }
            struct sc_tray_window *w = find_window_by_id(app, res->window_id);
            if (w && !w->closing) {
                if (w->active_cmds > 0) {
                    --w->active_cmds;
                }
                char snippet[180];
                flatten_snippet(snippet, sizeof(snippet), res->output);
                bool is_err = res->timed_out || res->exit_code != 0;
                char bar[384];
                if (res->timed_out) {
                    snprintf(bar, sizeof(bar), "[TIMEOUT %ums] %s%s%s",
                             (unsigned) res->duration_ms, res->name,
                             *snippet ? ": " : "", snippet);
                } else if (res->exit_code != 0) {
                    snprintf(bar, sizeof(bar), "[ERR %d, %ums] %s%s%s",
                             res->exit_code, (unsigned) res->duration_ms,
                             res->name, *snippet ? ": " : "", snippet);
                } else if (*snippet) {
                    snprintf(bar, sizeof(bar), "[OK %ums] %s: %s",
                             (unsigned) res->duration_ms, res->name, snippet);
                } else {
                    snprintf(bar, sizeof(bar), "[OK %ums] %s",
                             (unsigned) res->duration_ms, res->name);
                }
                if (w->active_cmds > 0) {
                    size_t len = strlen(bar);
                    if (len + 32 < sizeof(bar)) {
                        snprintf(bar + len, sizeof(bar) - len,
                                 " (%zu running)", w->active_cmds);
                    }
                }
                sc_terminal_batch(sc_win_host_terminal(w->host),
                                  *res->output ? res->output : bar, false);
                sc_win_host_set_status_bar(w->host, bar, is_err);
            }
            free(res);
            return false;
        }
        case SC_EVENT_UI_CHECK_UPDATES:
            if (!sc_updater_check_async(true)) {
                show_msg(app, "An update check or download is already running.",
                         MB_OK | MB_ICONINFORMATION);
            }
            return false;
        case SC_EVENT_UI_INSTALL_UPDATE:
            confirm_and_download_update(app);
            return false;
        case SC_EVENT_UPDATE_CHECK_RESULT: {
            struct sc_update_check_result *res = event->user.data1;
            if (!res) {
                return false;
            }
            if (!res->ok) {
                if (res->manual) {
                    char msg[224];
                    snprintf(msg, sizeof(msg),
                             "Failed to check for updates:\n%s", res->error);
                    show_msg(app, msg, MB_OK | MB_ICONWARNING);
                }
            } else if (res->available) {
                app->has_pending_update = true;
                app->pending_update = res->info;
                sc_win_tray_set_update_state(app->tray, true,
                                             app->update_downloading,
                                             res->info.version);
                char tip[96];
                snprintf(tip, sizeof(tip),
                         "Version v%s is available. Right-click tray to update.",
                         res->info.version);
                sc_win_tray_notify(app->tray, "jj-scrcpy Update", tip);
                if (res->manual) {
                    confirm_and_download_update(app);
                }
            } else if (res->manual) {
                char msg[128];
                snprintf(msg, sizeof(msg),
                         "You are already running the latest version (v%s).",
                         SCRCPY_TRAY_VERSION);
                show_msg(app, msg, MB_OK | MB_ICONINFORMATION);
            }
            free(res);
            return false;
        }
        case SC_EVENT_UPDATE_DOWNLOADED: {
            struct sc_update_download_result *done = event->user.data1;
            app->update_downloading = false;
            if (done) {
                if (sc_updater_launch_installer(done->installer_path)) {
                    request_exit_all(app);
                    free(done);
                    return true;
                }
                free(done);
            }
            sc_win_tray_set_update_state(app->tray, app->has_pending_update,
                                         false, app->pending_update.version);
            show_msg(app, "Failed to launch the downloaded installer.",
                     MB_OK | MB_ICONERROR);
            return false;
        }
        case SC_EVENT_UPDATE_FAILED: {
            struct sc_update_failed_result *fail = event->user.data1;
            app->update_downloading = false;
            sc_win_tray_set_update_state(app->tray, app->has_pending_update,
                                         false, app->pending_update.version);
            char msg[240];
            snprintf(msg, sizeof(msg), "Update failed:\n%s",
                     fail ? fail->error : "Unknown error");
            free(fail);
            show_msg(app, msg, MB_OK | MB_ICONERROR);
            return false;
        }
        case SC_EVENT_SESSION_PROGRESS:
        case SC_EVENT_SESSION_CONNECTED: {
            struct sc_tray_window *w = find_window_by_id(app, win_id);
            if (!w || w->fsm.state != SC_FSM_CONNECTING
                    || gen != w->fsm.active_generation) {
                break;
            }
            if (event->type == SC_EVENT_SESSION_PROGRESS) {
                sc_screen_set_waiting_view(&w->screen, event->user.code);
                return false;
            }
            sc_screen_set_waiting_view(&w->screen, SC_VIEW_FIRST_FRAME);
            if (app->opts->audio_playback) {
                if (app->audio_active_count == 0
                        && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
                    LOGE("SDL audio initialization failed: %s", SDL_GetError());
                    sc_reconnect_fsm_session_failed(&w->fsm, gen,
                                                    sc_tick_now());
                    break;
                }
                ++app->audio_active_count;
                w->audio_ref = true;
            }
            bool had_gamepad = SDL_WasInit(SDL_INIT_GAMEPAD) != 0;
            if (sc_session_start_media(w->session, &w->screen)) {
                if (app->opts->gamepad_input_mode != SC_GAMEPAD_INPUT_MODE_DISABLED
                        && (had_gamepad || SDL_WasInit(SDL_INIT_GAMEPAD))) {
                    ++app->gamepad_active_count;
                    w->gamepad_ref = true;
                }
                sc_reconnect_fsm_session_connected(&w->fsm, gen);
            } else {
                release_audio_ref(app, w);
                sc_reconnect_fsm_session_failed(&w->fsm, gen, sc_tick_now());
            }
            break;
        }
        case SC_EVENT_SESSION_DISCONNECTED: {
            struct sc_tray_window *w = find_window_by_id(app, win_id);
            if (w) {
                sc_reconnect_fsm_session_disconnected(&w->fsm, gen,
                                                      sc_tick_now());
            }
            break;
        }
        case SC_EVENT_SESSION_FAILED: {
            struct sc_tray_window *w = find_window_by_id(app, win_id);
            if (w) {
                sc_reconnect_fsm_session_failed(&w->fsm, gen, sc_tick_now());
            }
            break;
        }
        case SC_EVENT_SESSION_RETIRED: {
            struct sc_tray_window *w = find_window_by_id(app, win_id);
            if (w && w->fsm.state == SC_FSM_RETIRING && !w->fsm.retire_pending
                    && gen == w->fsm.active_generation) {
                release_audio_ref(app, w);
                sc_screen_enter_waiting(&w->screen);
                sc_reconnect_fsm_session_retired(&w->fsm, gen);
                trim_memory_if_idle(app);
            }
            break;
        }
        case SDL_EVENT_GAMEPAD_ADDED:
        case SDL_EVENT_GAMEPAD_REMOVED:
            for (size_t i = 0; i < app->window_count; ++i) {
                struct sc_tray_window *w = app->windows[i];
                if (!w->closing && w->fsm.state == SC_FSM_STREAMING) {
                    if (!sc_screen_handle_event(&w->screen, event)) {
                        sc_reconnect_fsm_session_failed(
                            &w->fsm, w->fsm.active_generation, sc_tick_now());
                    }
                }
            }
            return false;
        case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP: {
            struct sc_tray_window *w = get_primary_window(app);
            if (w && !w->closing && w->fsm.state == SC_FSM_STREAMING) {
                if (!sc_screen_handle_event(&w->screen, event)) {
                    sc_reconnect_fsm_session_failed(
                        &w->fsm, w->fsm.active_generation, sc_tick_now());
                    return true;
                }
            }
            return false;
        }
        default: {
            SDL_WindowID sdl_id = event_sdl_window_id(event);
            if (event->type == SDL_EVENT_WINDOW_FOCUS_GAINED && sdl_id) {
                struct sc_tray_window *fw = find_window_by_sdl_id(app, sdl_id);
                if (fw && !fw->closing) {
                    app->focused_window_id = fw->id;
                }
            }
            if (sdl_id) {
                struct sc_tray_window *w = find_window_by_sdl_id(app, sdl_id);
                if (!w || w->closing) {
                    if (event->type == SC_EVENT_OPEN_WINDOW) {
                        free(event->user.data1);
                    }
                    return false;
                }
                if (!sc_screen_handle_event(&w->screen, event)) {
                    sc_reconnect_fsm_session_failed(
                        &w->fsm, w->fsm.active_generation, sc_tick_now());
                    return true;
                }
                return false;
            }
            if (event->type == SC_EVENT_OPEN_WINDOW) {
                free(event->user.data1);
            }
            return false;
        }
    }
    return true;
}

static bool
check_canvas(struct sc_tray_window *w) {
    HWND canvas = sc_win_host_get_canvas_hwnd(w->host);
    RECT rect;
    int lw, lh, pw, ph;
    SDL_Window *window = w->screen.window;
    if (!IsWindow(sc_win_host_get_combo_hwnd(w->host))
            || GetParent(canvas) != sc_win_host_get_hwnd(w->host)
            || !GetClientRect(canvas, &rect)
            || !SDL_GetWindowSize(window, &lw, &lh)
            || !SDL_GetWindowSizeInPixels(window, &pw, &ph)
            || pw != rect.right || ph != rect.bottom) {
        LOGE("SDL and Win32 canvas geometry disagree");
        return false;
    }
    LOGI("SDL canvas: %dx%d (%dx%d pixels)", lw, lh, pw, ph);
    return true;
}

static bool
run_loop(struct sc_tray_app *app, int smoke_ms) {
    sc_tick smoke = smoke_ms ? sc_tick_now() + SC_TICK_FROM_MS(smoke_ms)
                             : INT64_MAX;
    sc_tick update_check_at = smoke_ms ? INT64_MAX
                                       : sc_tick_now() + SC_TICK_FROM_SEC(5);
    sc_tick next_animation = 0;
    sc_tick shutdown_limit = INT64_MAX;
    bool dirty = true;
    bool ok = true;
    if (smoke_ms) {
        for (size_t i = 0; i < app->window_count; ++i) {
            ok &= check_canvas(app->windows[i]);
        }
    }
    for (;;) {
        sc_tick now = sc_tick_now();
        if (now >= smoke) {
            request_exit_all(app);
            smoke = INT64_MAX;
        }
        if (now >= update_check_at && !app->exiting) {
            sc_updater_check_async(false);
            update_check_at = INT64_MAX;
        }
        if (app->exiting && shutdown_limit == INT64_MAX) {
            shutdown_limit = now + SC_TICK_FROM_SEC(10);
        }
        if (now >= shutdown_limit) {
            // Never tear down SDL or free live sinks underneath a stuck worker.
            LOGE("Session shutdown timed out");
            _Exit(EXIT_FAILURE);
        }

        size_t i = 0;
        while (i < app->window_count) {
            struct sc_tray_window *w = app->windows[i];
            struct sc_fsm_action a = sc_reconnect_fsm_poll(&w->fsm, now);
            switch (a.type) {
                case SC_FSM_ACTION_START:
                    update_waiting_view(w);
                    w->session = sc_session_create(a.generation, w->id,
                                                   app->opts, a.serial);
                    if (!w->session
                            || !sc_session_start_server(w->session,
                                                        w->fsm.auto_root)) {
                        sc_reconnect_fsm_session_failed(&w->fsm, a.generation,
                                                        now);
                    }
                    dirty = true;
                    continue;
                case SC_FSM_ACTION_RETIRE:
                    if (w->session) {
                        sc_session_request_stop(w->session);
                        sc_screen_detach(&w->screen);
                        update_waiting_view(w);
                        release_gamepad_ref(app, w);
                        sc_session_retirement_submit(&app->retirement,
                                                     w->session, a.generation,
                                                     w->id);
                        w->session = NULL;
                    } else {
                        update_waiting_view(w);
                        sc_reconnect_fsm_session_retired(&w->fsm, a.generation);
                    }
                    dirty = true;
                    continue;
                case SC_FSM_ACTION_EXIT:
                    destroy_window_at(app, i);
                    dirty = true;
                    continue;
                default:
                    ++i;
                    break;
            }
        }

        if (app->exiting && app->window_count == 0) {
            return ok;
        }

        if (dirty) {
            update_all_ui(app);
            dirty = false;
        }

        sc_tick deadline = MIN(smoke, shutdown_limit);
        deadline = MIN(deadline, update_check_at);
        bool animate = now >= next_animation;
        if (animate) {
            next_animation = now + SC_TICK_FROM_MS(33);
        }
        for (size_t j = 0; j < app->window_count; ++j) {
            struct sc_tray_window *w = app->windows[j];
            deadline = MIN(deadline, sc_reconnect_fsm_next_deadline(&w->fsm));
            if (sc_screen_loading(&w->screen)) {
                if (animate) {
                    sc_screen_refresh_loading(&w->screen);
                }
                deadline = MIN(deadline, next_animation);
            }
        }
        int wait = -1;
        if (deadline != INT64_MAX) {
            sc_tick ms = (deadline - sc_tick_now() + 999) / 1000;
            wait = CLAMP(ms, 0, INT_MAX);
        }
        SDL_Event event;
        if (SDL_WaitEventTimeout(&event, wait)) {
            if (smoke_ms && event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
                struct sc_tray_window *w =
                    find_window_by_sdl_id(app, event.window.windowID);
                if (w) {
                    ok &= check_canvas(w);
                }
            }
            dirty = handle_event(app, &event);
        }
    }
}

static void
drain_events(void) {
    SDL_Event e;
    while (sc_dequeue_event(SC_EVENT_ADB_DEVICES_UPDATED, &e)) {
        sc_adb_device_list_destroy(e.user.data1);
        free(e.user.data1);
    }
    while (sc_dequeue_event(SC_EVENT_UI_SELECT_DEVICE, &e)) {
        free(e.user.data1);
    }
    while (sc_dequeue_event(SC_EVENT_UI_TRAY_SELECT_DEVICE, &e)) {
        free(e.user.data1);
    }
    while (sc_dequeue_event(SC_EVENT_UI_NEW_WINDOW, &e)) {
        free(e.user.data1);
    }
    while (sc_dequeue_event(SC_EVENT_UI_IPC_LAUNCH, &e)) {
        free(e.user.data1);
    }
    while (sc_dequeue_event(SC_EVENT_OPEN_WINDOW, &e)) {
        free(e.user.data1);
    }
    while (sc_dequeue_event(SC_EVENT_UPDATE_CHECK_RESULT, &e)) {
        free(e.user.data1);
    }
    while (sc_dequeue_event(SC_EVENT_UPDATE_DOWNLOADED, &e)) {
        free(e.user.data1);
    }
    while (sc_dequeue_event(SC_EVENT_UPDATE_FAILED, &e)) {
        free(e.user.data1);
    }
    while (sc_dequeue_event(SC_EVENT_ADB_CMD_FINISHED, &e)) {
        free(e.user.data1);
    }
}

enum scrcpy_exit_code
scrcpy_tray_run(const struct scrcpy_options *options,
                const struct sc_tray_options *tray_opts) {
    struct sc_tray_app app = {.opts = options};
    enum scrcpy_exit_code result = SCRCPY_EXIT_FAILURE;
    const char *serial = options->serial;
    if (!serial && !options->select_usb && !options->select_tcpip) {
        serial = getenv("ANDROID_SERIAL");
    }
    if (serial && strlen(serial) >= 128) {
        LOGE("Invalid target serial");
        return result;
    }
    if (!net_init()) {
        return result;
    }
    if (!sc_adb_init()) {
        goto cleanup_net;
    }
    sc_sdl_set_hints(options->render_driver, options->disable_screensaver);
    if (!SDL_Init(SDL_INIT_EVENTS | SDL_INIT_VIDEO)) {
        LOGE("SDL initialization failed: %s", SDL_GetError());
        goto quit;
    }
    if (!sc_main_thread_init()) {
        goto quit;
    }
    SDL_SetEventFilter(sc_canvas_filter_key, NULL);
    sc_ui_settings_load(&app.ui_settings);
    app.tray = sc_win_tray_create();
    if (!app.tray) {
        LOGE("Windows tray initialization failed: %lu", GetLastError());
        goto destroy_main;
    }
    sc_adb_cmds_load(&app.adb_cmds);
    if (!open_window(&app, serial, NULL, tray_opts->start_in_tray, true)) {
        goto destroy_cmds;
    }
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T) -1, (SIZE_T) -1);
    if (!sc_session_retirement_start(&app.retirement)) {
        goto destroy_windows;
    }
    app.tracker = sc_adb_tracker_start();
    if (app.tracker) {
        if (run_loop(&app, tray_opts->smoke_test_ms)) {
            result = SCRCPY_EXIT_SUCCESS;
        }
        sc_adb_tracker_stop(app.tracker);
    }
    save_ui_settings(&app, NULL);
    sc_adb_cmds_shutdown();
    sc_updater_shutdown();
    sc_session_retirement_stop(&app.retirement);
    drain_events();
    sc_main_thread_stop();
destroy_windows:
    while (app.window_count > 0) {
        destroy_window_at(&app, app.window_count - 1);
    }
    free(app.windows);
    sc_adb_device_list_destroy(&app.devices);
destroy_cmds:
    sc_adb_cmds_destroy(&app.adb_cmds);
    sc_win_tray_destroy(app.tray);
destroy_main:
    sc_main_thread_destroy();
quit:
    SDL_Quit();
    sc_adb_destroy();
cleanup_net:
    net_cleanup();
    return result;
}
