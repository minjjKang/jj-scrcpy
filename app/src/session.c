#include "session.h"
#include <assert.h>
#include <inttypes.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>

#include "audio_player.h"
#include "controller.h"
#include "decoder.h"
#include "demuxer.h"
#include "events.h"
#include "file_pusher.h"
#include "hwdec.h"
#include "keyboard_sdk.h"
#include "mouse_sdk.h"
#include "recorder.h"
#include "screen.h"
#include "server.h"
#include "uhid/gamepad_uhid.h"
#include "uhid/keyboard_uhid.h"
#include "uhid/mouse_uhid.h"
#ifdef HAVE_USB
# include "usb/aoa_hid.h"
# include "usb/gamepad_aoa.h"
# include "usb/keyboard_aoa.h"
# include "usb/mouse_aoa.h"
# include "usb/usb.h"
#endif
#include "util/acksync.h"
#include "util/log.h"
#include "util/rand.h"
#include "util/str.h"
#include "util/term.h"
#include "util/timeout.h"
#include "util/tick.h"
#ifdef HAVE_V4L2
# include "v4l2_sink.h"
#endif
#include "video_regulator.h"

#define SC_BACKPRESSURE_THRESHOLD 8 // in-flight frames in video regulator

struct sc_session {
    uint64_t generation;
    uint32_t window_id;
    struct scrcpy_options options;
    char *serial;
    struct sc_server server;
    struct sc_audio_player audio_player;
    struct sc_demuxer video_demuxer;
    struct sc_demuxer audio_demuxer;
    struct sc_decoder video_decoder;
    struct sc_decoder audio_decoder;
    struct sc_hwdec hwdec;
    struct sc_recorder recorder;
    struct sc_video_regulator video_regulator;
#ifdef HAVE_V4L2
    struct sc_v4l2_sink v4l2_sink;
    struct sc_video_regulator v4l2_regulator;
#endif
    struct sc_controller controller;
    struct sc_file_pusher file_pusher;
#ifdef HAVE_USB
    struct sc_usb usb;
    struct sc_aoa aoa;
    // sequence/ack helper to synchronize clipboard and Ctrl+v via HID
    struct sc_acksync acksync;
#endif
    struct sc_uhid_devices uhid_devices;
    union {
        struct sc_keyboard_sdk keyboard_sdk;
        struct sc_keyboard_uhid keyboard_uhid;
#ifdef HAVE_USB
        struct sc_keyboard_aoa keyboard_aoa;
#endif
    };
    union {
        struct sc_mouse_sdk mouse_sdk;
        struct sc_mouse_uhid mouse_uhid;
#ifdef HAVE_USB
        struct sc_mouse_aoa mouse_aoa;
#endif
    };
    union {
        struct sc_gamepad_uhid gamepad_uhid;
#ifdef HAVE_USB
        struct sc_gamepad_aoa gamepad_aoa;
#endif
    };
    struct sc_timeout timeout;

    // Each flag is set only after the corresponding operation succeeds.
    bool server_started;
    bool file_pusher_initialized;
    bool recorder_initialized;
    bool recorder_started;
#ifdef HAVE_V4L2
    bool v4l2_sink_initialized;
    bool v4l2_regulator_initialized;
#endif
    bool video_regulator_initialized;
    bool video_demuxer_started;
    bool audio_demuxer_started;
    bool hwdec_initialized;
    bool video_decoder_initialized;
    bool video_decoder_started;
    bool audio_decoder_initialized;
    bool audio_decoder_started;
#ifdef HAVE_USB
    bool aoa_hid_initialized;
    bool keyboard_aoa_initialized;
    bool mouse_aoa_initialized;
    bool gamepad_aoa_initialized;
#endif
    bool controller_initialized;
    bool controller_started;
    bool bound;
    bool server_initialized;
    bool timeout_initialized;
    bool timeout_started;
};

static void
notify_session(struct sc_session *s, uint32_t legacy, uint32_t type) {
    if (s->generation) {
        sc_push_window_event_with_data(type, s->window_id,
                                       (void *) (uintptr_t) s->generation);
    } else if (legacy) {
        sc_push_event(legacy);
    }
}

static void
sc_decoder_on_ended(struct sc_decoder *decoder, bool success, void *userdata) {
    (void) decoder;

    if (!success) {
        notify_session(userdata, SC_EVENT_DECODER_ERROR,
                       SC_EVENT_SESSION_FAILED);
    }
}

static void
sc_recorder_on_ended(struct sc_recorder *recorder, bool success,
                     void *userdata) {
    (void) recorder;

    if (!success) {
        notify_session(userdata, SC_EVENT_RECORDER_ERROR,
                       SC_EVENT_SESSION_FAILED);
    }
}

static void
sc_video_demuxer_on_ended(struct sc_demuxer *demuxer,
                          enum sc_demuxer_status status, void *userdata) {
    (void) demuxer;

    // The device may not decide to disable the video
    assert(status != SC_DEMUXER_STATUS_DISABLED);

    if (status == SC_DEMUXER_STATUS_EOS) {
        notify_session(userdata, SC_EVENT_DEVICE_DISCONNECTED,
                       SC_EVENT_SESSION_DISCONNECTED);
    } else {
        notify_session(userdata, SC_EVENT_DEMUXER_ERROR,
                       SC_EVENT_SESSION_FAILED);
    }
}

static void
sc_audio_demuxer_on_ended(struct sc_demuxer *demuxer,
                          enum sc_demuxer_status status, void *userdata) {
    (void) demuxer;

    const struct sc_session *s = userdata;
    const struct scrcpy_options *options = &s->options;

    // Contrary to the video demuxer, keep mirroring if only the audio fails
    // (unless --require-audio is set).
    if (status == SC_DEMUXER_STATUS_EOS) {
        notify_session(userdata, SC_EVENT_DEVICE_DISCONNECTED,
                       SC_EVENT_SESSION_DISCONNECTED);
    } else if (status == SC_DEMUXER_STATUS_ERROR
            || (status == SC_DEMUXER_STATUS_DISABLED
                && options->require_audio)) {
        notify_session(userdata, SC_EVENT_DEMUXER_ERROR,
                       SC_EVENT_SESSION_FAILED);
    }
}

static void
sc_controller_on_ended(struct sc_controller *controller, bool error,
                       void *userdata) {
    // Note: this function may be called twice, once from the controller thread
    // and once from the receiver thread
    (void) controller;

    if (error) {
        notify_session(userdata, SC_EVENT_CONTROLLER_ERROR,
                       SC_EVENT_SESSION_FAILED);
    } else {
        notify_session(userdata, SC_EVENT_DEVICE_DISCONNECTED,
                       SC_EVENT_SESSION_DISCONNECTED);
    }
}

static void
sc_server_on_progress(enum sc_server_stage stage, void *userdata) {
    struct sc_session *s = userdata;
    if (s->generation) {
        static const enum sc_waiting_view views[] = {
            [SC_SERVER_PUSH] = SC_VIEW_PUSH,
            [SC_SERVER_TUNNEL] = SC_VIEW_TUNNEL,
            [SC_SERVER_START] = SC_VIEW_START,
        };
        sc_push_window_event_ex(SC_EVENT_SESSION_PROGRESS, s->window_id,
                                views[stage], (void *) (uintptr_t) s->generation);
    }
}

static void
sc_server_on_root_verified(struct sc_server *server, void *userdata) {
    (void) server;
    notify_session(userdata, 0, SC_EVENT_SESSION_ROOT_VERIFIED);
}

static void
sc_server_on_rooting(struct sc_server *server, void *userdata) {
    (void) server;
    notify_session(userdata, 0, SC_EVENT_SESSION_ROOTING);
}

static void
sc_server_on_connection_failed(struct sc_server *server, void *userdata) {
    if (server->root_failed) {
        notify_session(userdata, 0, SC_EVENT_SESSION_ROOT_FAILED);
        return;
    }

    notify_session(userdata, SC_EVENT_SERVER_CONNECTION_FAILED,
                       SC_EVENT_SESSION_FAILED);
}

static void
sc_server_on_connected(struct sc_server *server, void *userdata) {
    (void) server;

    notify_session(userdata, SC_EVENT_SERVER_CONNECTED,
                       SC_EVENT_SESSION_CONNECTED);
}

static void
sc_server_on_disconnected(struct sc_server *server, void *userdata) {
    (void) server;

    LOGD("Server disconnected");
    notify_session(userdata, 0, SC_EVENT_SESSION_DISCONNECTED);
}

static void
sc_timeout_on_timeout(struct sc_timeout *timeout, void *userdata) {
    (void) timeout;

    notify_session(userdata, SC_EVENT_TIME_LIMIT_REACHED,
                       SC_EVENT_UI_EXIT);
}

// Generate a scrcpy id to differentiate multiple running scrcpy instances
static uint32_t
scrcpy_generate_scid(void) {
    static atomic_uint_fast32_t scid_seq = 0;
    struct sc_rand rand;
    sc_rand_init(&rand);
    uint32_t seq = atomic_fetch_add(&scid_seq, 1);
    // Only use 31 bits to avoid issues with signed values on the Java-side
    return (sc_rand_u32(&rand) ^ (seq * 0x9E3779B1u)) & 0x7FFFFFFF;
}

static void
set_terminal_title_with_prefix(const char *value) {
    char title[128];
    memcpy(title, "scrcpy - ", 9);
    size_t trunc_len = sc_str_utf8_truncation_index(value, 128 - 9 - 1);
    assert(trunc_len <= 128 - 9 - 1);
    memcpy(&title[9], value, trunc_len);
    title[9 + trunc_len] = '\0';
    sc_term_set_title(title);
}

static bool
sc_init_video_hwdec(struct sc_hwdec *hwdec, enum sc_hwdec_mode mode,
                    struct sc_screen *screen) {
    enum AVHWDeviceType hw_type = AV_HWDEVICE_TYPE_NONE;
    const char *hw_device = NULL;
    SDL_Renderer *renderer = NULL;
    if (screen) {
        hw_type = sc_screen_get_hw_type(screen);
        hw_device = sc_screen_get_hw_device(screen);
        renderer = screen->renderer;
    }
    bool hw_forced = hw_type != AV_HWDEVICE_TYPE_NONE
                  && mode != SC_HWDEC_MODE_AUTO;
    if (sc_hwdec_init(hwdec, hw_type, hw_device, hw_forced, renderer)) {
        return true;
    }

    // The software decoder cannot fail
    assert(hw_type != AV_HWDEVICE_TYPE_NONE);

    if (mode != SC_HWDEC_MODE_AUTO) {
        LOGE("Hardware decoder %s unavailable",
             av_hwdevice_get_type_name(hw_type));
        return false;
    }

    // The screen created its interop according to the requested hardware
    // decoder mode, but in the end the hardware decoder is unavailable, fall
    // back to software decoding and replace the screen interop with a software
    // interop.
    LOGI("Hardware decoding unavailable; using software decoding");
    if (!sc_screen_disable_hwdec(screen)) {
        return false;
    }

    // Initialize software decoder
    return sc_hwdec_init(hwdec, AV_HWDEVICE_TYPE_NONE, NULL, false, NULL);
}

struct sc_session *
sc_session_create(uint64_t generation, uint32_t window_id,
                  const struct scrcpy_options *options, const char *serial) {
    struct sc_session *s = calloc(1, sizeof(*s));
    if (!s) {
        return NULL;
    }
    s->generation = generation;
    s->window_id = window_id;
    // Other option strings are owned by main() for the process lifetime.
    s->options = *options;
    if (serial) {
        s->serial = strdup(serial);
        if (!s->serial) {
            free(s);
            return NULL;
        }
        s->options.serial = s->serial;
        s->options.select_usb = false;
        s->options.select_tcpip = false;
    }
    return s;
}

bool
sc_session_start_server(struct sc_session *s, bool auto_root) {
    const struct scrcpy_options *options = &s->options;
    uint32_t scid = scrcpy_generate_scid();

    struct sc_server_params params = {
        .scid = scid,
        .auto_root = auto_root,
        .adb_tracked = s->generation != 0,
        .req_serial = options->serial,
        .select_usb = options->select_usb,
        .select_tcpip = options->select_tcpip,
        .log_level = options->log_level,
        .video_codec = options->video_codec,
        .audio_codec = options->audio_codec,
        .video_source = options->video_source,
        .audio_source = options->audio_source,
        .camera_facing = options->camera_facing,
        .crop = options->crop,
        .port_range = options->port_range,
        .tunnel_host = options->tunnel_host,
        .tunnel_port = options->tunnel_port,
        .min_size_alignment = options->min_size_alignment,
        .max_size = options->max_size,
        .video_bit_rate = options->video_bit_rate,
        .audio_bit_rate = options->audio_bit_rate,
        .max_fps = options->max_fps,
        .angle = options->angle,
        .screen_off_timeout = options->screen_off_timeout,
        .capture_orientation = options->capture_orientation,
        .capture_orientation_lock = options->capture_orientation_lock,
        .control = options->control,
        .display_id = options->display_id,
        .new_display = options->new_display,
        .vd_name = options->vd_name,
        .display_ime_policy = options->display_ime_policy,
        .video = options->video,
        .audio = options->audio,
        .audio_dup = options->audio_dup,
        .show_touches = options->show_touches,
        .stay_awake = options->stay_awake,
        .video_codec_options = options->video_codec_options,
        .audio_codec_options = options->audio_codec_options,
        .video_encoder = options->video_encoder,
        .audio_encoder = options->audio_encoder,
        .camera_id = options->camera_id,
        .camera_size = options->camera_size,
        .camera_ar = options->camera_ar,
        .camera_fps = options->camera_fps,
        .force_adb_forward = options->force_adb_forward,
        .power_off_on_close = options->power_off_on_close,
        .clipboard_autosync = options->clipboard_autosync,
        .downsize_on_error = options->downsize_on_error,
        .tcpip = options->tcpip,
        .tcpip_dst = options->tcpip_dst,
        .cleanup = options->cleanup,
        .power_on = options->power_on,
        .kill_adb_on_close = options->kill_adb_on_close,
        .camera_high_speed = options->camera_high_speed,
        .camera_torch = options->camera_torch,
        .camera_zoom = options->camera_zoom,
        .vd_destroy_content = options->vd_destroy_content,
        .vd_system_decorations = options->vd_system_decorations,
        .vd_desktop_mode = options->vd_desktop_mode,
        .keep_active = options->keep_active,
        .flex_display = options->flex_display,
        .ignore_video_encoder_constraints =
            options->ignore_video_encoder_constraints,
        .list = options->list,
    };

    static const struct sc_server_callbacks cbs = {
        .on_progress = sc_server_on_progress,
        .on_rooting = sc_server_on_rooting,
        .on_root_verified = sc_server_on_root_verified,
        .on_connection_failed = sc_server_on_connection_failed,
        .on_connected = sc_server_on_connected,
        .on_disconnected = sc_server_on_disconnected,
    };
    if (!sc_server_init(&s->server, &params, &cbs, s)) {
        return false;
    }
    s->server_initialized = true;
    s->server_started = sc_server_start(&s->server);
    return s->server_started;
}

bool
sc_session_bound(const struct sc_session *s) {
    return s->bound;
}

bool
sc_session_start_media(struct sc_session *s, struct sc_screen *screen) {
    struct scrcpy_options *options = &s->options;
    struct sc_acksync *acksync = NULL;
    if (options->gamepad_input_mode != SC_GAMEPAD_INPUT_MODE_DISABLED) {
        // On initialization, SDL posts an SDL_EVENT_GAMEPAD_ADDED event for
        // each gamepad already connected. Initialize the gamepad subsystem only
        // after await_for_server(), which would otherwise discard these events
        if (!SDL_Init(SDL_INIT_GAMEPAD)) {
            LOGE("Could not initialize SDL gamepad: %s", SDL_GetError());
            return false;
        }
    }

    // It is necessarily initialized here, since the device is connected
    struct sc_server_info *info = &s->server.info;

    const char *window_title =
        options->window_title ? options->window_title : info->device_name;
    assert(window_title);

    if (options->update_terminal_title) {
        set_terminal_title_with_prefix(window_title);
    }

    const char *serial = s->server.serial;
    assert(serial);

    struct sc_file_pusher *fp = NULL;

    if (options->window && options->control) {
        if (!sc_file_pusher_init(&s->file_pusher, &s->controller, serial,
                                 options->push_target)) {
            return false;
        }
        fp = &s->file_pusher;
        s->file_pusher_initialized = true;
    }

    bool has_video_buffer = options->video_buffer;
#ifdef HAVE_V4L2
    has_video_buffer |= options->v4l2_buffer;
#endif

    if (options->video) {
        static const struct sc_demuxer_callbacks video_demuxer_cbs = {
            .on_ended = sc_video_demuxer_on_ended,
        };
        // If a video buffer is present, then the recv date must be set
        bool set_recv_date = has_video_buffer;
        sc_demuxer_init(&s->video_demuxer, "video", s->server.video_socket,
                        set_recv_date, &video_demuxer_cbs, s);
    }

    if (options->audio) {
        static const struct sc_demuxer_callbacks audio_demuxer_cbs = {
            .on_ended = sc_audio_demuxer_on_ended,
        };
        sc_demuxer_init(&s->audio_demuxer, "audio", s->server.audio_socket,
                        false, &audio_demuxer_cbs, s);
    }

    static const struct sc_decoder_callbacks decoder_cbs = {
        .on_ended = sc_decoder_on_ended,
    };

    if (options->record_filename) {
        static const struct sc_recorder_callbacks recorder_cbs = {
            .on_ended = sc_recorder_on_ended,
        };
        if (!sc_recorder_init(&s->recorder, options->record_filename,
                              options->record_format, options->video,
                              options->audio, options->record_orientation,
                              &recorder_cbs, s)) {
            return false;
        }
        s->recorder_initialized = true;

        if (!sc_recorder_start(&s->recorder)) {
            return false;
        }
        s->recorder_started = true;

        if (options->video) {
            sc_packet_source_add_sink(&s->video_demuxer.packet_source,
                                      &s->recorder.video_packet_sink);
        }
        if (options->audio) {
            sc_packet_source_add_sink(&s->audio_demuxer.packet_source,
                                      &s->recorder.audio_packet_sink);
        }
    }

    struct sc_controller *controller = NULL;
    struct sc_key_processor *kp = NULL;
    struct sc_mouse_processor *mp = NULL;
    struct sc_gamepad_processor *gp = NULL;

    bool text_input = false;

    if (options->control) {
        static const struct sc_controller_callbacks controller_cbs = {
            .on_ended = sc_controller_on_ended,
        };

        if (!sc_controller_init(&s->controller, s->server.control_socket,
            &controller_cbs, s)) {
            return false;
        }
        s->controller_initialized = true;

        controller = &s->controller;

#ifdef HAVE_USB
        bool use_keyboard_aoa =
            options->keyboard_input_mode == SC_KEYBOARD_INPUT_MODE_AOA;
        bool use_mouse_aoa =
            options->mouse_input_mode == SC_MOUSE_INPUT_MODE_AOA;
        bool use_gamepad_aoa =
            options->gamepad_input_mode == SC_GAMEPAD_INPUT_MODE_AOA;
        if (use_keyboard_aoa || use_mouse_aoa || use_gamepad_aoa) {
            bool ok = sc_acksync_init(&s->acksync);
            if (!ok) {
                return false;
            }

            ok = sc_usb_init(&s->usb);
            if (!ok) {
                LOGE("Failed to initialize USB");
                sc_acksync_destroy(&s->acksync);
                return false;
            }

            assert(serial);
            struct sc_usb_device usb_device;
            ok = sc_usb_select_device(&s->usb, serial, &usb_device);
            if (!ok) {
                sc_usb_destroy(&s->usb);
                sc_acksync_destroy(&s->acksync);
                return false;
            }

            LOGI("USB device: %s (%04" PRIx16 ":%04" PRIx16 ") %s %s",
                 usb_device.serial, usb_device.vid, usb_device.pid,
                 usb_device.manufacturer, usb_device.product);

            ok = sc_usb_connect(&s->usb, usb_device.device, NULL, NULL);
            sc_usb_device_destroy(&usb_device);
            if (!ok) {
                LOGE("Failed to connect to USB device %s", serial);
                sc_usb_destroy(&s->usb);
                sc_acksync_destroy(&s->acksync);
                return false;
            }

            ok = sc_aoa_init(&s->aoa, &s->usb, &s->acksync);
            if (!ok) {
                LOGE("Failed to enable HID over AOA");
                sc_usb_disconnect(&s->usb);
                sc_usb_destroy(&s->usb);
                sc_acksync_destroy(&s->acksync);
                return false;
            }

            bool aoa_fail = false;
            if (use_keyboard_aoa) {
                if (sc_keyboard_aoa_init(&s->keyboard_aoa, &s->aoa)) {
                    s->keyboard_aoa_initialized = true;
                    kp = &s->keyboard_aoa.key_processor;
                } else {
                    LOGE("Could not initialize HID keyboard");
                    aoa_fail = true;
                    goto aoa_complete;
                }
            }

            if (use_mouse_aoa) {
                if (sc_mouse_aoa_init(&s->mouse_aoa, &s->aoa)) {
                    s->mouse_aoa_initialized = true;
                    mp = &s->mouse_aoa.mouse_processor;
                } else {
                    LOGE("Could not initialized HID mouse");
                    aoa_fail = true;
                    goto aoa_complete;
                }
            }

            if (use_gamepad_aoa) {
                sc_gamepad_aoa_init(&s->gamepad_aoa, &s->aoa);
                gp = &s->gamepad_aoa.gamepad_processor;
                s->gamepad_aoa_initialized = true;
            }

aoa_complete:
            if (aoa_fail || !sc_aoa_start(&s->aoa)) {
                sc_acksync_destroy(&s->acksync);
                sc_usb_disconnect(&s->usb);
                sc_usb_destroy(&s->usb);
                sc_aoa_destroy(&s->aoa);
                return false;
            }

            acksync = &s->acksync;

            s->aoa_hid_initialized = true;
        }
#else
        assert(options->keyboard_input_mode != SC_KEYBOARD_INPUT_MODE_AOA);
        assert(options->mouse_input_mode != SC_MOUSE_INPUT_MODE_AOA);
#endif

        struct sc_keyboard_uhid *uhid_keyboard = NULL;

        if (options->keyboard_input_mode == SC_KEYBOARD_INPUT_MODE_SDK) {
            sc_keyboard_sdk_init(&s->keyboard_sdk, &s->controller,
                                 options->key_inject_mode,
                                 options->forward_key_repeat);
            kp = &s->keyboard_sdk.key_processor;
            text_input = options->key_inject_mode != SC_KEY_INJECT_MODE_RAW;
        } else if (options->keyboard_input_mode
                == SC_KEYBOARD_INPUT_MODE_UHID) {
            bool ok = sc_keyboard_uhid_init(&s->keyboard_uhid, &s->controller);
            if (!ok) {
                return false;
            }
            kp = &s->keyboard_uhid.key_processor;
            uhid_keyboard = &s->keyboard_uhid;
        }

        if (options->mouse_input_mode == SC_MOUSE_INPUT_MODE_SDK) {
            sc_mouse_sdk_init(&s->mouse_sdk, &s->controller,
                              options->mouse_hover);
            mp = &s->mouse_sdk.mouse_processor;
        } else if (options->mouse_input_mode == SC_MOUSE_INPUT_MODE_UHID) {
            bool ok = sc_mouse_uhid_init(&s->mouse_uhid, &s->controller);
            if (!ok) {
                return false;
            }
            mp = &s->mouse_uhid.mouse_processor;
        }

        if (options->gamepad_input_mode == SC_GAMEPAD_INPUT_MODE_UHID) {
            sc_gamepad_uhid_init(&s->gamepad_uhid, &s->controller);
            gp = &s->gamepad_uhid.gamepad_processor;
        }

        struct sc_uhid_devices *uhid_devices = NULL;
        if (uhid_keyboard) {
            sc_uhid_devices_init(&s->uhid_devices, uhid_keyboard);
            uhid_devices = &s->uhid_devices;
        }

        sc_controller_configure(&s->controller, acksync, uhid_devices);

        if (!sc_controller_start(&s->controller)) {
            return false;
        }
        s->controller_started = true;
    }

    // There is a controller if and only if control is enabled
    assert(options->control == !!controller);

    if (options->window) {
        struct sc_screen_params screen_params = {
            .video = options->video_playback,
            .camera = options->video_source == SC_VIDEO_SOURCE_CAMERA,
            .flex_display = options->flex_display,
            .controller = controller,
            .fp = fp,
            .kp = kp,
            .mp = mp,
            .gp = gp,
            .mouse_bindings = options->mouse_bindings,
            .text_input = text_input,
            .legacy_paste = options->legacy_paste,
            .clipboard_autosync = options->clipboard_autosync,
            .shortcut_mods = options->shortcut_mods,
            .window_title = window_title,
            .always_on_top = options->always_on_top,
            .window_x = options->window_x,
            .window_y = options->window_y,
            .window_width = options->window_width,
            .window_height = options->window_height,
            .background_color = options->background_color,
            .window_aspect_ratio_lock = options->window_aspect_ratio_lock,
            .window_borderless = options->window_borderless,
            .render_fit = options->render_fit,
            .orientation = options->display_orientation,
            .mipmaps = options->mipmaps,
            .hwdec_mode = options->hwdec_mode,
            .fullscreen = options->fullscreen,
            .start_fps_counter = options->start_fps_counter,
        };

        if (s->generation) {
            struct sc_screen_bind_params bind = {.params = screen_params};
            if (!sc_screen_rebind(screen, &bind)) {
                return false;
            }
        } else if (!sc_screen_init(screen, &screen_params)) {
            return false;
        }
        s->bound = true;
    }

    bool needs_video_decoder = options->video_playback;
    bool needs_audio_decoder = options->audio_playback;
#ifdef HAVE_V4L2
    needs_video_decoder |= !!options->v4l2_device;
#endif
    if (needs_video_decoder) {
        struct sc_screen *output = options->video_playback ? screen : NULL;

        if (!sc_init_video_hwdec(&s->hwdec, options->hwdec_mode, output)) {
            return false;
        }
        s->hwdec_initialized = true;

        // If a video buffer is present, then the recv date must be forwarded
        // from the AVPacket to the AVFrame
        bool copy_opaque = has_video_buffer;
        if (!sc_decoder_init(&s->video_decoder, "video", &s->hwdec, copy_opaque,
                             &decoder_cbs, s)) {
            return false;
        }
        s->video_decoder_initialized = true;

        sc_packet_source_add_sink(&s->video_demuxer.packet_source,
                                  &s->video_decoder.packet_sink);

        if (!sc_decoder_start(&s->video_decoder)) {
            return false;
        }
        s->video_decoder_started = true;
    }

    if (needs_audio_decoder) {
        if (!sc_decoder_init(&s->audio_decoder, "audio", NULL, false,
                             &decoder_cbs, s)) {
            return false;
        }
        s->audio_decoder_initialized = true;

        sc_packet_source_add_sink(&s->audio_demuxer.packet_source,
                                  &s->audio_decoder.packet_sink);

        if (!sc_decoder_start(&s->audio_decoder)) {
            return false;
        }
        s->audio_decoder_started = true;
    }

    if (options->video_playback) {
        assert(options->window);
        assert(s->bound);
        struct sc_frame_source *src = &s->video_decoder.frame_source;
        if (options->video_buffer) {
            uint32_t backpressure_threshold = SC_BACKPRESSURE_THRESHOLD;
#ifdef HAVE_V4L2
            if (options->v4l2_device && options->v4l2_buffer
                    && options->v4l2_buffer < options->video_buffer) {
                // Disable the backpressure threshold for this video regulator,
                // it will be handled by the v4l2 video regulator
                backpressure_threshold = 0; // disabled
            }
#endif
            if (!sc_video_regulator_init(&s->video_regulator,
                                         options->video_buffer, true,
                                         backpressure_threshold)) {
                return false;
            }
            s->video_regulator_initialized = true;
            sc_frame_source_add_sink(src, &s->video_regulator.frame_sink);
            src = &s->video_regulator.frame_source;
        }

        sc_frame_source_add_sink(src, &screen->frame_sink);
    }

    if (options->audio_playback) {
        sc_audio_player_init(&s->audio_player, options->audio_buffer,
                             options->audio_output_buffer);
        sc_frame_source_add_sink(&s->audio_decoder.frame_source,
                                 &s->audio_player.frame_sink);
    }

#ifdef HAVE_V4L2
    if (options->v4l2_device) {
        if (!sc_v4l2_sink_init(&s->v4l2_sink, options->v4l2_device)) {
            return false;
        }

        struct sc_frame_source *src = &s->video_decoder.frame_source;
        if (options->v4l2_buffer) {
            uint32_t backpressure_threshold = SC_BACKPRESSURE_THRESHOLD;
            if (options->video_playback && options->video_buffer
                    && options->video_buffer <= options->v4l2_buffer) {
                // Disable the backpressure threshold for this video
                // regulator, it will be handled by the display video regulator
                backpressure_threshold = 0; // disabled
            }
            if (!sc_video_regulator_init(&s->v4l2_regulator,
                                         options->v4l2_buffer,
                                         true, backpressure_threshold)) {
                return false;
            }
            s->v4l2_regulator_initialized = true;
            sc_frame_source_add_sink(src, &s->v4l2_regulator.frame_sink);
            src = &s->v4l2_regulator.frame_source;
        }

        sc_frame_source_add_sink(src, &s->v4l2_sink.frame_sink);

        s->v4l2_sink_initialized = true;
    }
#endif

    // Now that the header values have been consumed, the socket(s) will
    // receive the stream(s). Start the demuxer(s).

    if (options->video) {
        if (!sc_demuxer_start(&s->video_demuxer)) {
            return false;
        }
        s->video_demuxer_started = true;
    }

    if (options->audio) {
        if (!sc_demuxer_start(&s->audio_demuxer)) {
            return false;
        }
        s->audio_demuxer_started = true;
    }

    // If the device screen is to be turned off, send the control message after
    // everything is set up
    if (options->control && options->turn_screen_off) {
        struct sc_control_msg msg;
        msg.type = SC_CONTROL_MSG_TYPE_SET_DISPLAY_POWER;
        msg.set_display_power.on = false;

        if (!sc_controller_push_msg(&s->controller, &msg)) {
            LOGW("Could not request 'set display power'");
        }
    }

    if (options->time_limit) {
        bool ok = sc_timeout_init(&s->timeout);
        if (!ok) {
            return false;
        }

        s->timeout_initialized = true;

        sc_tick deadline = sc_tick_now() + options->time_limit;
        static const struct sc_timeout_callbacks cbs = {
            .on_timeout = sc_timeout_on_timeout,
        };

        ok = sc_timeout_start(&s->timeout, deadline, &cbs, s);
        if (!ok) {
            return false;
        }

        s->timeout_started = true;
    }

    if (options->control && options->start_app) {
        assert(controller);

        char *name = strdup(options->start_app);
        if (!name) {
            LOG_OOM();
            return false;
        }

        struct sc_control_msg msg;
        msg.type = SC_CONTROL_MSG_TYPE_START_APP;
        msg.start_app.name = name;

        if (!sc_controller_push_msg(controller, &msg)) {
            LOGW("Could not request start app '%s'", name);
            free(name);
        }
    }

    return true;
}

void
sc_session_request_stop(struct sc_session *s) {
    if (s->timeout_started) {
        sc_timeout_stop(&s->timeout);
    }

    // The demuxer is not stopped explicitly, because it will stop by itself on
    // end-of-stream
#ifdef HAVE_USB
    if (s->aoa_hid_initialized) {
        sc_aoa_stop(&s->aoa);
        sc_usb_stop(&s->usb);
    }
#endif
    if (s->controller_started) {
        sc_controller_stop(&s->controller);
    }
    if (s->file_pusher_initialized) {
        sc_file_pusher_stop(&s->file_pusher);
    }
    if (s->video_decoder_started) {
        sc_decoder_stop(&s->video_decoder);
    }
    if (s->audio_decoder_started) {
        sc_decoder_stop(&s->audio_decoder);
    }
    if (s->video_regulator_initialized) {
        sc_video_regulator_stop(&s->video_regulator);
    }
#ifdef HAVE_V4L2
    if (s->v4l2_regulator_initialized) {
        sc_video_regulator_stop(&s->v4l2_regulator);
    }
#endif
    if (s->recorder_initialized) {
        sc_recorder_stop(&s->recorder);
    }
    if (s->server_started) {
        // shutdown the sockets and kill the server
        sc_server_stop(&s->server);
    }
}

void
sc_session_join(struct sc_session *s) {
    if (s->video_decoder_started) {
        sc_decoder_join(&s->video_decoder);
    }

    if (s->audio_decoder_started) {
        sc_decoder_join(&s->audio_decoder);
    }

    if (s->timeout_started) {
        sc_timeout_join(&s->timeout);
    }

    // now that the sockets are shutdown, the demuxer and controller are
    // interrupted, we can join them
    if (s->video_demuxer_started) {
        sc_demuxer_join(&s->video_demuxer);
    }

    if (s->audio_demuxer_started) {
        sc_demuxer_join(&s->audio_demuxer);
    }

    if (s->file_pusher_initialized) {
        sc_file_pusher_join(&s->file_pusher);
    }
    if (s->controller_started) {
        sc_controller_join(&s->controller);
    }
    if (s->recorder_started) {
        sc_recorder_join(&s->recorder);
    }
    if (s->server_started) {
        sc_server_join(&s->server);
    }
}

void
sc_session_destroy(struct sc_session *s) {
    if (s->timeout_initialized) {
        sc_timeout_destroy(&s->timeout);
    }
    if (s->video_regulator_initialized) {
        sc_video_regulator_destroy(&s->video_regulator);
    }

#ifdef HAVE_V4L2
    if (s->v4l2_regulator_initialized) {
        sc_video_regulator_destroy(&s->v4l2_regulator);
    }
    if (s->v4l2_sink_initialized) {
        sc_v4l2_sink_destroy(&s->v4l2_sink);
    }
#endif

#ifdef HAVE_USB
    if (s->aoa_hid_initialized) {
        sc_aoa_join(&s->aoa);
        sc_aoa_destroy(&s->aoa);
        sc_usb_join(&s->usb);
        sc_usb_disconnect(&s->usb);
        sc_usb_destroy(&s->usb);

        if (s->keyboard_aoa_initialized) {
            sc_keyboard_aoa_destroy(&s->keyboard_aoa);
        }
        if (s->mouse_aoa_initialized) {
            sc_mouse_aoa_destroy(&s->mouse_aoa);
        }
        if (s->gamepad_aoa_initialized) {
            sc_gamepad_aoa_destroy(&s->gamepad_aoa);
        }
    }
#endif

    if (s->video_decoder_initialized) {
        sc_decoder_destroy(&s->video_decoder);
    }

    // The hwdec must outlive the video decoder
    if (s->hwdec_initialized) {
        sc_hwdec_destroy(&s->hwdec);
    }

    if (s->audio_decoder_initialized) {
        sc_decoder_destroy(&s->audio_decoder);
    }

    if (s->file_pusher_initialized) {
        sc_file_pusher_destroy(&s->file_pusher);
    }

    if (s->controller_initialized) {
        sc_controller_destroy(&s->controller);
    }

#ifdef HAVE_USB
    if (s->aoa_hid_initialized) {
        // Must be destroyed after the controller is joined
        sc_acksync_destroy(&s->acksync);
    }
#endif

    if (s->recorder_initialized) {
        sc_recorder_destroy(&s->recorder);
    }

    if (s->server_initialized) {
        sc_server_destroy(&s->server);
    }
    free(s->serial);
    free(s);
}
