#ifndef SC_ADB_COMMANDS_H
#define SC_ADB_COMMANDS_H

#include "common.h"

#include <stdbool.h>
#include <stddef.h>

struct sc_custom_adb_cmd {
    char name[128];
    char command[512];
};

struct sc_custom_adb_cmd_list {
    struct sc_custom_adb_cmd *items;
    size_t count;
    size_t cap;
};

struct sc_adb_cmd_result {
    char name[128];
    char output[2048];
    int exit_code;
    bool timed_out;
    bool launched;
};

void
sc_adb_cmds_destroy(struct sc_custom_adb_cmd_list *list);

bool
sc_adb_cmds_add(struct sc_custom_adb_cmd_list *list, const char *name,
                const char *command);

bool
sc_adb_cmds_update(struct sc_custom_adb_cmd_list *list, size_t index,
                   const char *name, const char *command);

bool
sc_adb_cmds_remove(struct sc_custom_adb_cmd_list *list, size_t index);

bool
sc_adb_cmds_parse(const char *text, struct sc_custom_adb_cmd_list *out);

char *
sc_adb_cmds_serialize(const struct sc_custom_adb_cmd_list *list);

bool
sc_adb_cmds_tokenize_args(const char *command, char ***out_argv,
                          size_t *out_argc);

void
sc_adb_cmds_free_argv(char **argv, size_t argc);

#ifdef _WIN32
bool
sc_adb_cmds_load(struct sc_custom_adb_cmd_list *out);

bool
sc_adb_cmds_save(const struct sc_custom_adb_cmd_list *list);

bool
sc_adb_cmds_run_async(const char *serial, const char *name,
                      const char *command);

void
sc_adb_cmds_shutdown(void);
#endif

#endif
