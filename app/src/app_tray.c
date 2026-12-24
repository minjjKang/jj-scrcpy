#include "app_tray.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sys/win/adb_commands.h"
#include "sys/win/updater.h"
#include "sys/win/win_host.h"
#include "adb/adb.h"
#include "events.h"
#include "screen.h"
#include "sdl_hints.h"
#include "session_retirement.h"
#include "util/log.h"
#include "util/str.h"

#ifndef SCRCPY_TRAY_VERSION
# define SCRCPY_TRAY_VERSION "1.0.0"
#endif

struct sc_tray_app {
    const struct scrcpy_options *opts;
    struct sc_win_host *host;
    struct sc_screen screen;
    struct sc_adb_tracker *tracker;
    struct sc_adb_device_list devices;
    struct sc_reconnect_fsm fsm;
    struct sc_session *session;
    struct sc_session_retirement retirement;
    bool has_pending_update;
    bool update_downloading;
    struct sc_update_info pending_update;
    struct sc_custom_adb_cmd_list adb_cmds;
};

static void
show_msg(struct sc_tray_app *app, const char *text, UINT flags) {
    wchar_t *wtext = sc_str_to_wchars(text);
    if (wtext) {
        MessageBoxW(sc_win_host_get_hwnd(app->host), wtext, L"scrcpy-tray",
                    flags);
        free(wtext);
    }
}

static bool
device_ready_for_cmd(const struct sc_tray_app *app) {
    return app->fsm.online && *app->fsm.target_serial;
}

static void
sync_command_menu(struct sc_tray_app *app) {
    sc_win_host_set_commands(app->host, &app->adb_cmds,
                             device_ready_for_cmd(app));
}

static void
run_custom_command(struct sc_tray_app *app, size_t index) {
    if (!device_ready_for_cmd(app)) {
        show_msg(app, "No connected device to send command to.",
                 MB_OK | MB_ICONWARNING);
        return;
    }
    if (index >= app->adb_cmds.count) {
        return;
    }
    const struct sc_custom_adb_cmd *cmd = &app->adb_cmds.items[index];
    if (!sc_adb_cmds_run_async(app->fsm.target_serial, cmd->name, cmd->command)) {
        show_msg(app, "Another custom ADB command is already running.",
                 MB_OK | MB_ICONINFORMATION);
    }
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
    int ans = MessageBoxW(sc_win_host_get_hwnd(app->host), wmsg,
                          L"scrcpy-tray Update",
                          MB_YESNO | MB_ICONINFORMATION);
    free(wmsg);
    if (ans == IDYES) {
        if (sc_updater_download_async(&app->pending_update)) {
            app->update_downloading = true;
            sc_win_host_set_update_state(app->host, true, true,
                                         app->pending_update.version);
            sc_win_host_notify(app->host, "scrcpy-tray Update",
                               "Downloading update in background...");
        } else {
            show_msg(app, "An update operation is already in progress.",
                     MB_OK | MB_ICONINFORMATION);
        }
    }
}

static void
update_devices(struct sc_tray_app *app, struct sc_adb_device_list *snapshot) {
    sc_adb_device_list_destroy(&app->devices);
    app->devices = *snapshot;
    free(snapshot);

    // -d/-e constrain the initial choice. The user can still switch later.
    const struct scrcpy_options *o = app->opts;
    if (!*app->fsm.target_serial && (o->select_usb || o->select_tcpip)) {
        for (size_t i = 0; i < app->devices.count; ++i) {
            const struct sc_adb_entry *d = &app->devices.items[i];
            if (sc_adb_state_online(d->state)
                    && (sc_adb_device_get_type(d->serial)
                        == SC_ADB_DEVICE_TYPE_USB) == o->select_usb) {
                sc_reconnect_fsm_select_device(&app->fsm, d->serial, &app->devices);
                break;
            }
        }
    } else {
        sc_reconnect_fsm_devices_updated(&app->fsm, &app->devices);
    }
}

static void
show(struct sc_tray_app *app) {
    sc_reconnect_fsm_show_from_tray(&app->fsm);
    sc_win_host_visible(app->host, true);
}

static bool
handle_event(struct sc_tray_app *app, SDL_Event *event) {
    struct sc_reconnect_fsm *f = &app->fsm;
    uint64_t gen = event->type >= SDL_EVENT_USER
                 ? (uintptr_t) event->user.data1 : 0;
    switch (event->type) {
        case SC_EVENT_ADB_DEVICES_UPDATED:
            update_devices(app, event->user.data1);
            break;
        case SC_EVENT_UI_SELECT_DEVICE: {
            char *serial = event->user.data1;
            if (sc_reconnect_fsm_select_device(f, serial, &app->devices)) {
                show(app);
            }
            free(serial);
            break;
        }
        case SC_EVENT_UI_RECONNECT:
            sc_adb_tracker_refresh(app->tracker);
            sc_reconnect_fsm_reconnect_now(f);
            break;
        case SC_EVENT_UI_HIDE_TO_TRAY:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            sc_reconnect_fsm_hide_to_tray(f);
            sc_win_host_visible(app->host, false);
            if (f->state == SC_FSM_HIDDEN_IN_TRAY) {
                SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T) -1,
                                         (SIZE_T) -1);
            }
            break;
        case SC_EVENT_UI_SHOW_FROM_TRAY:
            show(app);
            break;
        case SC_EVENT_UI_EXIT:
        case SDL_EVENT_QUIT:
            if (!gen || gen == f->active_generation) {
                sc_reconnect_fsm_request_exit(f);
            }
            break;
        case SC_EVENT_UI_RUN_ADB_CMD:
            run_custom_command(app, (size_t) (uintptr_t) event->user.data1);
            return false;
        case SC_EVENT_UI_MANAGE_ADB_CMDS: {
            bool add_mode = event->user.data1 != NULL;
            int run_idx = -1;
            bool changed = sc_win_host_manage_commands_dialog(
                app->host, &app->adb_cmds, add_mode,
                device_ready_for_cmd(app), &run_idx);
            if (changed) {
                sc_adb_cmds_save(&app->adb_cmds);
                sync_command_menu(app);
            }
            if (run_idx >= 0) {
                run_custom_command(app, (size_t) run_idx);
            }
            return false;
        }
        case SC_EVENT_ADB_CMD_FINISHED: {
            struct sc_adb_cmd_result *res = event->user.data1;
            if (!res) {
                return false;
            }
            if (res->exit_code == 0 && !res->timed_out && !*res->output) {
                char tip[192];
                snprintf(tip, sizeof(tip), "Command '%s' succeeded.", res->name);
                sc_win_host_notify(app->host, "ADB Command", tip);
            } else {
                char msg[2304];
                if (res->timed_out) {
                    snprintf(msg, sizeof(msg),
                             "Command '%s' timed out.\n%s%s",
                             res->name, *res->output ? "\n" : "", res->output);
                } else {
                    snprintf(msg, sizeof(msg),
                             "Command '%s' exited with code %d.%s%s",
                             res->name, res->exit_code,
                             *res->output ? "\n\n" : "", res->output);
                }
                UINT icon = (res->exit_code == 0 && !res->timed_out)
                          ? MB_ICONINFORMATION : MB_ICONWARNING;
                show_msg(app, msg, MB_OK | icon);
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
                sc_win_host_set_update_state(app->host, true,
                                             app->update_downloading,
                                             res->info.version);
                char tip[96];
                snprintf(tip, sizeof(tip),
                         "Version v%s is available. Right-click tray to update.",
                         res->info.version);
                sc_win_host_notify(app->host, "scrcpy-tray Update", tip);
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
                    sc_reconnect_fsm_request_exit(f);
                    free(done);
                    return true;
                }
                free(done);
            }
            sc_win_host_set_update_state(app->host, app->has_pending_update,
                                         false, app->pending_update.version);
            show_msg(app, "Failed to launch the downloaded installer.",
                     MB_OK | MB_ICONERROR);
            return false;
        }
        case SC_EVENT_UPDATE_FAILED: {
            struct sc_update_failed_result *fail = event->user.data1;
            app->update_downloading = false;
            sc_win_host_set_update_state(app->host, app->has_pending_update,
                                         false, app->pending_update.version);
            char msg[240];
            snprintf(msg, sizeof(msg), "Update failed:\n%s",
                     fail ? fail->error : "Unknown error");
            free(fail);
            show_msg(app, msg, MB_OK | MB_ICONERROR);
            return false;
        }
        case SC_EVENT_SESSION_CONNECTED:
            if (f->state == SC_FSM_CONNECTING && gen == f->active_generation) {
                if (app->opts->audio_playback && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
                    LOGE("SDL audio initialization failed: %s", SDL_GetError());
                    sc_reconnect_fsm_session_failed(f, gen, sc_tick_now());
                } else if (sc_session_start_media(app->session, &app->screen)) {
                    sc_reconnect_fsm_session_connected(f, gen);
                } else {
                    sc_reconnect_fsm_session_failed(f, gen, sc_tick_now());
                }
            }
            break;
        case SC_EVENT_SESSION_DISCONNECTED:
            sc_reconnect_fsm_session_disconnected(f, gen, sc_tick_now());
            break;
        case SC_EVENT_SESSION_FAILED:
            sc_reconnect_fsm_session_failed(f, gen, sc_tick_now());
            break;
            case SC_EVENT_SESSION_RETIRED:
                if (f->state == SC_FSM_RETIRING && !f->retire_pending
                        && gen == f->active_generation) {
                    if (SDL_WasInit(SDL_INIT_AUDIO)) {
                        SDL_QuitSubSystem(SDL_INIT_AUDIO);
                    }
                sc_screen_enter_waiting(&app->screen);
                sc_screen_set_status_text(&app->screen, "Disconnected");
                SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T) -1,
                                         (SIZE_T) -1);
                sc_reconnect_fsm_session_retired(f, gen);
                }
                break;
        default:
            if (!sc_screen_handle_event(&app->screen, event)) {
                sc_reconnect_fsm_session_failed(f, f->active_generation,
                                                sc_tick_now());
                break;
            }
            return false;
    }
    return true;
}

static bool
check_canvas(struct sc_tray_app *app) {
    HWND canvas = sc_win_host_get_canvas_hwnd(app->host);
    RECT rect;
    int w, h, pw, ph;
    SDL_Window *window = app->screen.window;
    if (!IsWindow(sc_win_host_get_combo_hwnd(app->host))
            || GetParent(canvas) != sc_win_host_get_hwnd(app->host)
            || !GetClientRect(canvas, &rect)
            || !SDL_GetWindowSize(window, &w, &h)
            || !SDL_GetWindowSizeInPixels(window, &pw, &ph)
            || pw != rect.right || ph != rect.bottom) {
        LOGE("SDL and Win32 canvas geometry disagree");
        return false;
    }
    LOGI("SDL canvas: %dx%d (%dx%d pixels)", w, h, pw, ph);
    return true;
}

static bool
run_loop(struct sc_tray_app *app, int smoke_ms) {
    struct sc_reconnect_fsm *f = &app->fsm;
    sc_tick smoke = smoke_ms ? sc_tick_now() + SC_TICK_FROM_MS(smoke_ms)
                             : INT64_MAX;
    sc_tick update_check_at = smoke_ms ? INT64_MAX
                                       : sc_tick_now() + SC_TICK_FROM_SEC(5);
    sc_tick shutdown_limit = INT64_MAX;
    bool dirty = true;
    bool ok = !smoke_ms || check_canvas(app);
    for (;;) {
        sc_tick now = sc_tick_now();
        if (now >= smoke) {
            sc_reconnect_fsm_request_exit(f);
            smoke = INT64_MAX;
        }
        if (now >= update_check_at && !f->exiting) {
            sc_updater_check_async(false);
            update_check_at = INT64_MAX;
        }
        if (f->exiting && shutdown_limit == INT64_MAX) {
            shutdown_limit = now + SC_TICK_FROM_SEC(10);
        }
        if (now >= shutdown_limit) {
            // Never tear down SDL or free live sinks underneath a stuck worker.
            LOGE("Session shutdown timed out");
            _Exit(EXIT_FAILURE);
        }
        struct sc_fsm_action a = sc_reconnect_fsm_poll(f, now);
        switch (a.type) {
            case SC_FSM_ACTION_START:
                sc_screen_set_status_text(&app->screen, "Connecting...");
                app->session = sc_session_create(a.generation, app->opts, a.serial);
                if (!app->session || !sc_session_start_server(app->session)) {
                    sc_reconnect_fsm_session_failed(f, a.generation, now);
                }
                dirty = true;
                continue;
            case SC_FSM_ACTION_RETIRE:
                if (app->session) {
                    sc_session_request_stop(app->session);
                    sc_screen_detach(&app->screen);
                    sc_screen_set_status_text(&app->screen, "Disconnected");
                    if (app->opts->gamepad_input_mode != SC_GAMEPAD_INPUT_MODE_DISABLED
                            && SDL_WasInit(SDL_INIT_GAMEPAD)) {
                        SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
                    }
                    sc_session_retirement_submit(&app->retirement, app->session,
                                                 a.generation);
                    app->session = NULL;
                } else {
                    sc_screen_set_status_text(&app->screen, "Disconnected");
                    sc_reconnect_fsm_session_retired(f, a.generation);
                }
                dirty = true;
                continue;
            case SC_FSM_ACTION_EXIT:
                return ok;
            default:
                break;
        }
        if (dirty) {
            sc_win_host_update(app->host, &app->devices, f);
            sync_command_menu(app);
            dirty = false;
        }
        sc_tick deadline = MIN(smoke, shutdown_limit);
        deadline = MIN(deadline, update_check_at);
        deadline = MIN(deadline, sc_reconnect_fsm_next_deadline(f));
        int wait = -1;
        if (deadline != INT64_MAX) {
            sc_tick ms = (deadline - sc_tick_now() + 999) / 1000;
            wait = CLAMP(ms, 0, INT_MAX);
        }
        SDL_Event event;
        if (SDL_WaitEventTimeout(&event, wait)) {
            if (smoke_ms && event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
                ok &= check_canvas(app);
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
    sc_reconnect_fsm_init(&app.fsm);
    const char *serial = options->serial;
    if (!serial && !options->select_usb && !options->select_tcpip) {
        serial = getenv("ANDROID_SERIAL");
    }
    if (serial && !sc_reconnect_fsm_select_device(&app.fsm, serial, &app.devices)) {
        LOGE("Invalid target serial");
        return result;
    }
    if (tray_opts->start_in_tray) {
        sc_reconnect_fsm_hide_to_tray(&app.fsm);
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
    app.host = sc_win_host_create(options);
    if (!app.host) {
        LOGE("Windows host initialization failed: %lu", GetLastError());
        goto destroy_main;
    }
    struct sc_screen_params params = {
        .native_hwnd = sc_win_host_get_canvas_hwnd(app.host),
        .host_resize_cb = sc_win_host_resize,
        .host_aspect_cb = sc_win_host_set_aspect,
        .host_fullscreen_cb = sc_win_host_fullscreen,
        .host_title_cb = sc_win_host_title,
        .host_userdata = app.host,
        .window_title = "scrcpy-tray",
        .video = true,
        .render_fit = options->render_fit,
        .hwdec_mode = options->hwdec_mode,
        .shortcut_mods = options->shortcut_mods,
    };
    if (!sc_screen_init(&app.screen, &params)) {
        goto destroy_host;
    }
    sc_screen_set_status_text(&app.screen, "Disconnected");
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T) -1, (SIZE_T) -1);
    sc_adb_cmds_load(&app.adb_cmds);
    sync_command_menu(&app);
    if (!sc_session_retirement_start(&app.retirement)) {
        goto destroy_screen;
    }
    app.tracker = sc_adb_tracker_start();
    if (app.tracker) {
        if (!app.fsm.hidden_in_tray) {
            sc_win_host_visible(app.host, true);
        }
        if (run_loop(&app, tray_opts->smoke_test_ms)) {
            result = SCRCPY_EXIT_SUCCESS;
        }
        sc_adb_tracker_stop(app.tracker);
    }
    sc_adb_cmds_shutdown();
    sc_updater_shutdown();
    sc_session_retirement_stop(&app.retirement);
    drain_events();
    sc_adb_cmds_destroy(&app.adb_cmds);
    sc_main_thread_stop();
destroy_screen:
    sc_screen_interrupt(&app.screen);
    sc_screen_join(&app.screen);
    sc_screen_destroy(&app.screen);
destroy_host:
    sc_win_host_destroy(app.host);
destroy_main:
    sc_main_thread_destroy();
quit:
    SDL_Quit();
    sc_adb_destroy();
cleanup_net:
    net_cleanup();
    return result;
}
