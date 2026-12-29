#ifndef SC_ADB_COMMANDS_H
#define SC_ADB_COMMANDS_H

#include "common.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum sc_cmd_target {
    SC_TARGET_CMD,
    SC_TARGET_POWERSHELL,
    SC_TARGET_SERIAL,
    SC_TARGET_COUNT,
};

enum sc_cmd_kind {
    SC_CMD_KIND_COMMAND = 0,
    SC_CMD_KIND_SEPARATOR = 1,
};

enum sc_cmd_pin {
    SC_CMD_PIN_NONE = 0,
    SC_CMD_PIN_TOP = 1,
    SC_CMD_PIN_BOTTOM = 2,
};

enum sc_cmd_option {
    SC_CMD_DEVICE_REQUIRED = 1,
    SC_CMD_ROOT_REQUIRED = 2,
    SC_CMD_DOUBLE_CHECK = 4,
};

bool
sc_adb_cmd_enabled(unsigned options, bool online, bool rooted);

struct sc_custom_adb_cmd {
    char name[128];
    char command[4096];
    enum sc_cmd_kind kind;
    enum sc_cmd_target target;
    enum sc_cmd_pin pin;
    unsigned options;
};

struct sc_custom_adb_cmd_list {
    struct sc_custom_adb_cmd *items;
    size_t count;
    size_t cap;
};

struct sc_adb_cmd_result {
    uint32_t window_id;
    char name[128];
    char output[2048];
    int exit_code;
    uint32_t duration_ms;
    bool timed_out;
    bool launched;
};

void
sc_adb_cmds_destroy(struct sc_custom_adb_cmd_list *list);

bool
sc_adb_cmds_add(struct sc_custom_adb_cmd_list *list, const char *name,
                const char *command);

bool
sc_adb_cmds_add_ex(struct sc_custom_adb_cmd_list *list, const char *name,
                   const char *command, enum sc_cmd_pin pin);

bool
sc_adb_cmds_insert_separator(struct sc_custom_adb_cmd_list *list,
                             size_t insert_at, enum sc_cmd_pin pin);

bool
sc_adb_cmds_update(struct sc_custom_adb_cmd_list *list, size_t index,
                   const char *name, const char *command);

bool
sc_adb_cmds_set_pin(struct sc_custom_adb_cmd_list *list, size_t index,
                    enum sc_cmd_pin pin);

bool
sc_adb_cmds_move(struct sc_custom_adb_cmd_list *list, size_t from, size_t to);

// Insert before slot (count means append), using indices before removal.
// Returns false for invalid input or an unchanged visible order.
bool
sc_adb_cmds_reorder(struct sc_custom_adb_cmd_list *list, size_t from,
                    size_t slot, enum sc_cmd_pin pin);

bool
sc_adb_cmds_remove(struct sc_custom_adb_cmd_list *list, size_t index);

bool
sc_adb_cmds_parse(const char *text, struct sc_custom_adb_cmd_list *out);

char *
sc_adb_cmds_serialize(const struct sc_custom_adb_cmd_list *list);

// Returns an owned copy with the active device added to plain adb commands.
char *
sc_adb_cmds_add_device(const char *text);

bool
sc_adb_cmds_parse_direct_adb(const char *line, char ***out_argv,
                             size_t *out_argc);

void
sc_adb_cmds_free_argv(char **argv, size_t argc);

#ifdef _WIN32
wchar_t *
sc_adb_cmds_environment(const char *serial);

bool
sc_adb_cmds_load(struct sc_custom_adb_cmd_list *out);

bool
sc_adb_cmds_save(const struct sc_custom_adb_cmd_list *list);

bool
sc_adb_cmds_run_async(uint32_t window_id, const char *serial, const char *name,
                      const char *command);

void
sc_adb_cmds_shutdown(void);
#endif

#endif
