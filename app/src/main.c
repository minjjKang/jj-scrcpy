#include "common.h"

#include <stdbool.h>
#include <stdio.h>
#ifdef HAVE_V4L2
# include <libavdevice/avdevice.h>
#endif
#include <SDL3/SDL.h>

#include "cli.h"
#include "events.h"
#include "options.h"
#include "scrcpy.h"
#ifdef HAVE_USB
# include "usb/scrcpy_otg.h"
#endif
#include "util/log.h"
#include "util/net.h"
#include "util/term.h"
#include "version.h"

#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#include "sys/win/win_host.h"
#include "util/str.h"
#endif

static int
main_scrcpy(int argc, char *argv[]) {
#ifdef _WIN32
    // disable buffering, we want logs immediately
    // even line buffering (setvbuf() with mode _IOLBF) is not sufficient
    setbuf(stdout, NULL);
    setbuf(stderr, NULL);
#endif

    printf("scrcpy " SCRCPY_VERSION
           " <https://github.com/Genymobile/scrcpy>\n");

    // Configure logs before parsing the arguments, which may log messages
    sc_log_configure();

    struct scrcpy_cli_args args = {
        .opts = scrcpy_options_default,
        .help = false,
        .version = false,
        .pause_on_exit = SC_PAUSE_ON_EXIT_UNDEFINED,
    };

#ifndef NDEBUG
    args.opts.log_level = SC_LOG_LEVEL_DEBUG;
#endif

    enum scrcpy_exit_code ret;

    bool term_title_saved = false;

    if (!scrcpy_init_from_argv(&args, argc, argv)) {
        ret = SCRCPY_EXIT_FAILURE;
        goto end;
    }

#ifdef _WIN32
    if (!GetConsoleWindow()) {
        args.opts.update_terminal_title = false;
    }
#endif
    if (args.opts.update_terminal_title) {
        sc_term_save_title();
        sc_term_set_title("scrcpy");
        term_title_saved = true;
    }

    if (args.help) {
        scrcpy_print_usage(argv[0]);
        ret = SCRCPY_EXIT_SUCCESS;
        goto end;
    }

    if (args.version) {
        scrcpy_print_version();
        ret = SCRCPY_EXIT_SUCCESS;
        goto end;
    }

#ifdef _WIN32
    // Recording and explicit TCP/IP setup are one-shot operations. Retrying
    // them automatically could overwrite a recording or change the target.
    if (!args.tray.legacy && !args.opts.list
#ifdef HAVE_USB
            && !args.opts.otg
#endif
            && args.opts.window && args.opts.video_playback
            && !args.opts.record_filename && !args.opts.tcpip) {
        HANDLE instance = NULL;
        if (!args.tray.allow_multiple && !args.tray.smoke_test_ms) {
            instance = CreateMutexW(NULL, FALSE, L"Local\\JjScrcpySingleInstance");
            if (!instance) {
                ret = SCRCPY_EXIT_FAILURE;
                goto end;
            }
            if (GetLastError() == ERROR_ALREADY_EXISTS) {
                if (!args.tray.start_in_tray) {
                    HWND hwnd = NULL;
                    for (int attempt = 0; attempt < 20; ++attempt) {
                        hwnd = FindWindowW(SC_TRAY_CLASS, NULL);
                        if (!hwnd) {
                            hwnd = FindWindowW(SC_HOST_CLASS, NULL);
                        }
                        if (hwnd) {
                            break;
                        }
                        Sleep(25);
                    }
                    bool sent = false;
                    if (hwnd) {
                        const char *serial = args.opts.serial;
                        COPYDATASTRUCT cds = {
                            .dwData = SC_IPC_OPEN_WINDOW,
                            .cbData = (serial && *serial)
                                    ? (DWORD) (strlen(serial) + 1) : 0,
                            .lpData = (serial && *serial) ? (void *) serial : NULL,
                        };
                        DWORD_PTR res = 0;
                        sent = SendMessageTimeoutW(hwnd, WM_COPYDATA, 0,
                                                   (LPARAM) &cds,
                                                   SMTO_ABORTIFHUNG, 2000,
                                                   &res) != 0;
                    }
                    if (!sent) {
                        UINT msg = RegisterWindowMessageW(SC_ACTIVATE_MESSAGE);
                        if (msg) {
                            PostMessageW(hwnd ? hwnd : HWND_BROADCAST, msg, 0, 0);
                        }
                    }
                }
                CloseHandle(instance);
                ret = SCRCPY_EXIT_SUCCESS;
                goto end;
            }
        }
        args.opts.update_terminal_title = false;
        ret = scrcpy_tray_run(&args.opts, &args.tray);
        if (instance) {
            CloseHandle(instance);
        }
        goto end;
    }
#endif

#ifdef HAVE_V4L2
    if (args.opts.v4l2_device) {
        avdevice_register_all();
    }
#endif

    if (!net_init()) {
        ret = SCRCPY_EXIT_FAILURE;
        goto end;
    }

    if (!sc_main_thread_init()) {
        ret = SCRCPY_EXIT_FAILURE;
        goto net_cleanup;
    }

#ifdef HAVE_USB
    ret = args.opts.otg ? scrcpy_otg(&args.opts) : scrcpy(&args.opts);
#else
    ret = scrcpy(&args.opts);
#endif

    sc_main_thread_destroy();

net_cleanup:
    net_cleanup();

end:
#ifdef _WIN32
    if (!GetConsoleWindow()) {
        args.pause_on_exit = SC_PAUSE_ON_EXIT_FALSE;
    }
#endif
    if (args.pause_on_exit == SC_PAUSE_ON_EXIT_TRUE ||
            (args.pause_on_exit == SC_PAUSE_ON_EXIT_IF_ERROR &&
                ret != SCRCPY_EXIT_SUCCESS)) {
        printf("Press Enter to continue...\n");
        getchar();
    }

    if (term_title_saved) {
        sc_term_set_title(""); // fallback if restore is ignored
        sc_term_restore_title();
    }

    return ret;
}

int
main(int argc, char *argv[]) {
#ifndef _WIN32
    return main_scrcpy(argc, argv);
#else
    (void) argc;
    (void) argv;
    typedef BOOL (WINAPI *set_dpi_fn)(HANDLE);
    set_dpi_fn set_dpi = (set_dpi_fn) (void *) GetProcAddress(
        GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext");
    if (set_dpi) {
        set_dpi((HANDLE) -4); // PER_MONITOR_AWARE_V2
    } else {
        SetProcessDPIAware();
    }
    int wargc;
    wchar_t **wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (!wargv) {
        LOG_OOM();
        return SCRCPY_EXIT_FAILURE;
    }

    char **argv_utf8 = malloc((wargc + 1) * sizeof(*argv_utf8));
    if (!argv_utf8) {
        LOG_OOM();
        LocalFree(wargv);
        return SCRCPY_EXIT_FAILURE;
    }

    argv_utf8[wargc] = NULL;

    for (int i = 0; i < wargc; ++i) {
        argv_utf8[i] = sc_str_from_wchars(wargv[i]);
        if (!argv_utf8[i]) {
            LOG_OOM();
            for (int j = 0; j < i; ++j) {
                free(argv_utf8[j]);
            }
            LocalFree(wargv);
            free(argv_utf8);
            return SCRCPY_EXIT_FAILURE;
        }
    }

    LocalFree(wargv);

    int ret = main_scrcpy(wargc, argv_utf8);

    for (int i = 0; i < wargc; ++i) {
        free(argv_utf8[i]);
    }
    free(argv_utf8);

    return ret;
#endif
}
