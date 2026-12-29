#ifndef SC_WIN_HOST_H
#define SC_WIN_HOST_H

#include <winsock2.h>
#include <windows.h>
#include "options.h"
#include "reconnect_fsm.h"
#include "sys/win/adb_commands.h"
#include "sys/win/ui_settings.h"

#define SC_TRAY_CLASS L"JjScrcpyTrayWindow"
#define SC_HOST_CLASS L"JjScrcpyHostWindow"
#define SC_ACTIVATE_MESSAGE L"JjScrcpyActivateWindow"
#define SC_SHUTDOWN_MESSAGE L"JjScrcpyShutdownForUpdate"
#define SC_IPC_OPEN_WINDOW 1u

struct sc_win_tray;
struct sc_win_tray *sc_win_tray_create(void);
void sc_win_tray_destroy(struct sc_win_tray *tray);
void sc_win_tray_update(struct sc_win_tray *tray,
                        const struct sc_adb_device_list *list,
                        const char *const *active_serials,
                        size_t active_count,
                        size_t window_count,
                        size_t visible_count,
                        size_t connected_count,
                        size_t connecting_count,
                        const char *single_name);
void sc_win_tray_set_update_state(struct sc_win_tray *tray, bool available,
                                  bool downloading, const char *version);
void sc_win_tray_notify(struct sc_win_tray *tray, const char *title,
                        const char *body);

struct sc_win_host;
struct sc_terminal *
sc_win_host_terminal(struct sc_win_host *host);
struct sc_win_host *sc_win_host_create(uint32_t id,
                                       const struct scrcpy_options *options,
                                       const struct sc_ui_settings *settings,
                                       const RECT *anchor_rect);
void sc_win_host_destroy(struct sc_win_host *host);
void sc_win_host_get_settings(struct sc_win_host *host,
                              struct sc_ui_settings *out);
void sc_win_host_visible(struct sc_win_host *host, bool visible);
bool sc_win_host_is_visible(struct sc_win_host *host);
bool sc_win_host_get_rect(struct sc_win_host *host, RECT *out);
void sc_win_host_update(struct sc_win_host *host,
                        const struct sc_adb_device_list *list,
                        const struct sc_reconnect_fsm *fsm);
void sc_win_host_set_commands(struct sc_win_host *host,
                              const struct sc_custom_adb_cmd_list *cmds);
bool sc_win_host_edit_command(struct sc_win_host *host,
                              struct sc_custom_adb_cmd_list *cmds, int index,
                              enum sc_cmd_pin default_pin);
void sc_win_host_set_status_bar(struct sc_win_host *host, const char *text,
                                bool is_error);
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
