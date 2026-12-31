#ifndef SC_EVENTS_H
#define SC_EVENTS_H

#include "common.h"

#include <stdbool.h>
#include <stdint.h>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_init.h>

enum {
    SC_EVENT_ADB_DEVICES_UPDATED = SDL_EVENT_USER,
    SC_EVENT_SESSION_ROOTING,
    SC_EVENT_SESSION_ROOT_VERIFIED,
    SC_EVENT_SESSION_ROOT_FAILED,
    SC_EVENT_SESSION_PROGRESS,
    SC_EVENT_SESSION_CONNECTED,
    SC_EVENT_SESSION_FAILED,
    SC_EVENT_SESSION_DISCONNECTED,
    SC_EVENT_SESSION_RETIRED,
    SC_EVENT_UI_SELECT_DEVICE,
    SC_EVENT_UI_TOGGLE_AUTO_ROOT,
    SC_EVENT_UI_RECONNECT,
    SC_EVENT_UI_HIDE_TO_TRAY,
    SC_EVENT_UI_SHOW_FROM_TRAY,
    SC_EVENT_UI_EXIT,
    SC_EVENT_UI_CLOSE_WINDOW,
    SC_EVENT_UI_NEW_WINDOW,
    SC_EVENT_UI_TRAY_SELECT_DEVICE,
    SC_EVENT_UI_IPC_LAUNCH,
    SC_EVENT_UI_RECONNECT_ALL,
    SC_EVENT_UI_CHECK_UPDATES,
    SC_EVENT_UI_INSTALL_UPDATE,
    SC_EVENT_UPDATE_CHECK_RESULT,
    SC_EVENT_UPDATE_DOWNLOADED,
    SC_EVENT_UPDATE_FAILED,
    SC_EVENT_UI_RUN_ADB_CMD,
    SC_EVENT_UI_ADD_ADB_CMD,
    SC_EVENT_UI_EDIT_ADB_CMD,
    SC_EVENT_UI_DELETE_ADB_CMD,
    SC_EVENT_UI_PIN_ADB_CMD,
    SC_EVENT_UI_ADD_ADB_SEP,
    SC_EVENT_UI_MOVE_ADB_CMD,
    SC_EVENT_UI_SETTINGS_CHANGED,
    SC_EVENT_UI_APPEARANCE_CHANGED,
    SC_EVENT_ADB_CMD_FINISHED,
    SC_EVENT_HOST_RESIZE,
    SC_EVENT_CANVAS_CHAR,
    SC_EVENT_NEW_FRAME,
    SC_EVENT_OPEN_WINDOW,
    SC_EVENT_DEVICE_DISCONNECTED,
    SC_EVENT_SERVER_CONNECTION_FAILED,
    SC_EVENT_SERVER_CONNECTED,
    SC_EVENT_DEMUXER_ERROR,
    SC_EVENT_DECODER_ERROR,
    SC_EVENT_RECORDER_ERROR,
    SC_EVENT_TIME_LIMIT_REACHED,
    SC_EVENT_CONTROLLER_ERROR,
    SC_EVENT_AOA_OPEN_ERROR,
    SC_EVENT_DISCONNECTED_ICON_LOADED,
    SC_EVENT_DISCONNECTED_TIMEOUT,
};

bool
sc_push_event_impl(uint32_t type, void *ptr, const char *name);

#define sc_push_event(TYPE) sc_push_event_impl(TYPE, NULL, # TYPE)
#define sc_push_event_with_data(TYPE, PTR) sc_push_event_impl(TYPE, PTR, # TYPE)

bool
sc_push_window_event_impl(uint32_t type, uint32_t window_id, int32_t code,
                          void *ptr, const char *name);

#define sc_push_window_event(TYPE, WIN_ID) \
    sc_push_window_event_impl(TYPE, WIN_ID, 0, NULL, #TYPE)
#define sc_push_window_event_with_data(TYPE, WIN_ID, PTR) \
    sc_push_window_event_impl(TYPE, WIN_ID, 0, PTR, #TYPE)
#define sc_push_window_event_ex(TYPE, WIN_ID, CODE, PTR) \
    sc_push_window_event_impl(TYPE, WIN_ID, CODE, PTR, #TYPE)

bool sc_dequeue_event(uint32_t type, SDL_Event *event);

typedef SDL_MainThreadCallback sc_runnable_fn;

bool
sc_main_thread_init(void);

void
sc_main_thread_destroy(void);

bool
sc_run_on_main_thread(sc_runnable_fn run, void *userdata, bool wait_complete);

// Reject new runnables after this call
void
sc_main_thread_stop(void);

#ifdef _WIN32
void
sc_set_windows_ctrl_c_handler(void);
#endif

#endif
