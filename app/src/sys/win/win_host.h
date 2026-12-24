#ifndef SC_WIN_HOST_H
#define SC_WIN_HOST_H

#include <winsock2.h>
#include <windows.h>
#include "options.h"
#include "reconnect_fsm.h"
#include "sys/win/adb_commands.h"
#include "sys/win/ui_settings.h"

#define SC_HOST_CLASS L"JjScrcpyHostWindow"
#define SC_ACTIVATE_MESSAGE L"JjScrcpyActivateWindow"
#define SC_SHUTDOWN_MESSAGE L"JjScrcpyShutdownForUpdate"

struct sc_win_host;
struct sc_win_host *sc_win_host_create(const struct scrcpy_options *options,
                                       const struct sc_ui_settings *settings);
void sc_win_host_destroy(struct sc_win_host *host);
void sc_win_host_get_settings(struct sc_win_host *host,
                              struct sc_ui_settings *out);
void sc_win_host_visible(struct sc_win_host *host, bool visible);
void sc_win_host_update(struct sc_win_host *host,
                        const struct sc_adb_device_list *list,
                        const struct sc_reconnect_fsm *fsm);
void sc_win_host_set_commands(struct sc_win_host *host,
                              const struct sc_custom_adb_cmd_list *cmds);
bool sc_win_host_manage_commands_dialog(struct sc_win_host *host,
                                        struct sc_custom_adb_cmd_list *cmds,
                                        int initial_select_index,
                                        int *out_run_index);
void sc_win_host_set_status_bar(struct sc_win_host *host, const char *text,
                                bool is_error);
void sc_win_host_set_update_state(struct sc_win_host *host, bool available,
                                  bool downloading, const char *version);
void sc_win_host_notify(struct sc_win_host *host, const char *title,
                        const char *body);
void sc_win_host_resize(void *userdata, int width, int height);
void sc_win_host_set_aspect(void *userdata, int width, int height);
void sc_win_host_fullscreen(void *userdata, bool fullscreen);
void sc_win_host_title(void *userdata, const char *title);
HWND sc_win_host_get_hwnd(struct sc_win_host *host);
HWND sc_win_host_get_canvas_hwnd(struct sc_win_host *host);
HWND sc_win_host_get_combo_hwnd(struct sc_win_host *host);
HWND sc_win_host_get_panel_hwnd(struct sc_win_host *host);
HWND sc_win_host_get_statusbar_hwnd(struct sc_win_host *host);
bool sc_win_host_is_panel_expanded(struct sc_win_host *host);

#endif
