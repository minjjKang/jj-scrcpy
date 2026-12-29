#include "scrcpy.h"

#include <assert.h>
#include <stdlib.h>
#include <SDL3/SDL.h>

#include "adb/adb.h"
#include "events.h"
#include "screen.h"
#include "sdl_hints.h"
#include "session.h"
#include "util/log.h"

static enum scrcpy_exit_code
event_loop(struct sc_screen *screen) {
    SDL_Event event;
    while (SDL_WaitEvent(&event)) {
        switch (event.type) {
            case SC_EVENT_DEVICE_DISCONNECTED:
                LOGW("Device disconnected");
                if (screen) {
                    if (!sc_screen_handle_event(screen, &event)) {
                        return SCRCPY_EXIT_FAILURE;
                    }
                }
                return SCRCPY_EXIT_DISCONNECTED;
            case SC_EVENT_DEMUXER_ERROR:
                LOGE("Demuxer error");
                return SCRCPY_EXIT_FAILURE;
            case SC_EVENT_CONTROLLER_ERROR:
                LOGE("Controller error");
                return SCRCPY_EXIT_FAILURE;
            case SC_EVENT_DECODER_ERROR:
                LOGE("Decoder error");
                return SCRCPY_EXIT_FAILURE;
            case SC_EVENT_RECORDER_ERROR:
                LOGE("Recorder error");
                return SCRCPY_EXIT_FAILURE;
            case SC_EVENT_AOA_OPEN_ERROR:
                LOGE("AOA open error");
                return SCRCPY_EXIT_FAILURE;
            case SC_EVENT_TIME_LIMIT_REACHED:
                LOGI("Time limit reached");
                return SCRCPY_EXIT_SUCCESS;
            case SDL_EVENT_QUIT:
                LOGD("User requested to quit");
                return SCRCPY_EXIT_SUCCESS;
            default:
                if (screen) {
                    if (!sc_screen_handle_event(screen, &event)) {
                        return SCRCPY_EXIT_FAILURE;
                    }
                }
                break;
        }
    }
    return SCRCPY_EXIT_FAILURE;
}

// Return true on success, false on error
static bool
await_for_server(bool *connected) {
    SDL_Event event;
    while (SDL_WaitEvent(&event)) {
        switch (event.type) {
            case SDL_EVENT_QUIT:
                if (connected) {
                    *connected = false;
                }
                return true;
            case SC_EVENT_SERVER_CONNECTION_FAILED:
                return false;
            case SC_EVENT_SERVER_CONNECTED:
                if (connected) {
                    *connected = true;
                }
                return true;
            default:
                break;
        }
    }

    LOGE("SDL_WaitEvent() error: %s", SDL_GetError());
    return false;
}

enum scrcpy_exit_code
scrcpy(struct scrcpy_options *options) {
    if (!SDL_Init(SDL_INIT_EVENTS)) {
        return SCRCPY_EXIT_FAILURE;
    }
    atexit(SDL_Quit);
    if (!sc_adb_init()) {
        return SCRCPY_EXIT_FAILURE;
    }
    struct sc_session *s = sc_session_create(0, 0, options, options->serial);
    if (!s) {
        sc_adb_destroy();
        return SCRCPY_EXIT_FAILURE;
    }
    struct sc_screen screen;
    enum scrcpy_exit_code ret = SCRCPY_EXIT_FAILURE;
#ifdef _WIN32
    sc_set_windows_ctrl_c_handler();
#endif

    // Set hints before starting the server thread to avoid race conditions in
    // SDL
    sc_sdl_set_hints(options->render_driver, options->disable_screensaver);

    if (!sc_session_start_server(s, false)) {
        goto end;
    }

    if (options->list) {
        bool ok = await_for_server(NULL);
        ret = ok ? SCRCPY_EXIT_SUCCESS : SCRCPY_EXIT_FAILURE;
        goto end;
    }

    // playback implies capture
    assert(!options->video_playback || options->video);
    assert(!options->audio_playback || options->audio);

    if (options->window ||
            (options->control && options->clipboard_autosync)) {
        // Initialize the video subsystem even if --no-video or
        // --no-video-playback is passed so that clipboard synchronization
        // still works.
        // <https://github.com/Genymobile/scrcpy/issues/4418>
        if (!SDL_Init(SDL_INIT_VIDEO)) {
            // If it fails, it is an error only if video playback is enabled
            if (options->video_playback) {
                LOGE("Could not initialize SDL video: %s", SDL_GetError());
                goto end;
            } else {
                LOGW("Could not initialize SDL video: %s", SDL_GetError());
            }
        }
    }

    if (options->audio_playback) {
        if (!SDL_Init(SDL_INIT_AUDIO)) {
            LOGE("Could not initialize SDL audio: %s", SDL_GetError());
            goto end;
        }
    }

    if (options->gamepad_input_mode != SC_GAMEPAD_INPUT_MODE_DISABLED) {
        // Detect the joysticks while the server is starting, but do not
        // initialize the gamepad subsystem yet, so that the
        // SDL_EVENT_GAMEPAD_ADDED events are not discarded by
        // await_for_server()
        if (!SDL_Init(SDL_INIT_JOYSTICK)) {
            LOGE("Could not initialize SDL joystick: %s", SDL_GetError());
            goto end;
        }
    }

    // Await for server without blocking Ctrl+C handling
    bool connected;
    if (!await_for_server(&connected)) {
        LOGE("Server connection failed");
        goto end;
    }

    if (!connected) {
        // This is not an error, user requested to quit
        LOGD("User requested to quit");
        ret = SCRCPY_EXIT_SUCCESS;
        goto end;
    }

    LOGD("Server connected");
    if (sc_session_start_media(s, &screen)) {
        ret = event_loop(options->window ? &screen : NULL);
    }

end:
    sc_main_thread_stop();
    sc_session_request_stop(s);
    if (sc_session_bound(s)) {
        sc_screen_interrupt(&screen);
        if (ret == SCRCPY_EXIT_DISCONNECTED) {
            sc_screen_handle_disconnection(&screen);
        }
        sc_screen_hide_window(&screen);
    }
    sc_session_join(s);
    if (sc_session_bound(s)) {
        sc_screen_join(&screen);
        sc_screen_destroy(&screen);
    }
    sc_session_destroy(s);
    sc_adb_destroy();
    return ret;
}
