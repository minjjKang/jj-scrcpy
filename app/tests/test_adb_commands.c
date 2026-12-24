#include "common.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "sys/win/adb_commands.h"

static void
test_parse_serialize(void) {
    struct sc_custom_adb_cmd_list list = {0};
    assert(sc_adb_cmds_add(&list, "Screen Off", "shell input keyevent 26"));
    assert(sc_adb_cmds_add(&list, "화면 켜기", "shell\tinput\nkeyevent 224"));
    assert(sc_adb_cmds_add(&list, "  Trimmed  ", "  shell getprop ro.product.model  "));
    assert(list.count == 3);
    assert(!sc_adb_cmds_add(&list, "   ", "shell ls"));
    assert(!sc_adb_cmds_add(&list, "EmptyCmd", "  \t "));

    char *serialized = sc_adb_cmds_serialize(&list);
    assert(serialized != NULL);

    struct sc_custom_adb_cmd_list parsed = {0};
    assert(sc_adb_cmds_parse(serialized, &parsed));
    free(serialized);
    assert(parsed.count == 3);
    assert(strcmp(parsed.items[0].name, "Screen Off") == 0);
    assert(strcmp(parsed.items[0].command, "shell input keyevent 26") == 0);
    assert(strcmp(parsed.items[1].name, "화면 켜기") == 0);
    assert(strcmp(parsed.items[1].command, "shell input keyevent 224") == 0);
    assert(strcmp(parsed.items[2].name, "Trimmed") == 0);
    assert(strcmp(parsed.items[2].command, "shell getprop ro.product.model") == 0);

    assert(sc_adb_cmds_update(&parsed, 1, "Wake", "shell input keyevent 224"));
    assert(strcmp(parsed.items[1].name, "Wake") == 0);
    assert(sc_adb_cmds_remove(&parsed, 0));
    assert(parsed.count == 2);
    assert(strcmp(parsed.items[0].name, "Wake") == 0);
    assert(!sc_adb_cmds_remove(&parsed, 5));

    sc_adb_cmds_destroy(&parsed);
    sc_adb_cmds_destroy(&list);

    struct sc_custom_adb_cmd_list empty = {0};
    assert(sc_adb_cmds_parse("# comment\r\n\nno-tab-line\n", &empty));
    assert(empty.count == 0);
    sc_adb_cmds_destroy(&empty);
}

static void
test_tokenize(void) {
    char **argv = NULL;
    size_t argc = 0;

    assert(sc_adb_cmds_tokenize_args("shell input keyevent 26", &argv, &argc));
    assert(argc == 4);
    assert(strcmp(argv[0], "shell") == 0);
    assert(strcmp(argv[3], "26") == 0);
    sc_adb_cmds_free_argv(argv, argc);

    assert(sc_adb_cmds_tokenize_args("ADB shell \"echo hello world\"", &argv, &argc));
    assert(argc == 2);
    assert(strcmp(argv[0], "shell") == 0);
    assert(strcmp(argv[1], "echo hello world") == 0);
    sc_adb_cmds_free_argv(argv, argc);

    assert(sc_adb_cmds_tokenize_args("adb.exe shell 'a b' \"c\\\"d\"", &argv, &argc));
    assert(argc == 3);
    assert(strcmp(argv[0], "shell") == 0);
    assert(strcmp(argv[1], "a b") == 0);
    assert(strcmp(argv[2], "c\"d") == 0);
    sc_adb_cmds_free_argv(argv, argc);

    assert(!sc_adb_cmds_tokenize_args("", &argv, &argc));
    assert(!sc_adb_cmds_tokenize_args("   ", &argv, &argc));
    assert(!sc_adb_cmds_tokenize_args("adb", &argv, &argc));
    assert(!sc_adb_cmds_tokenize_args("shell \"unterminated", &argv, &argc));
}

int
main(int argc, char *argv[]) {
    (void) argc;
    (void) argv;
    test_parse_serialize();
    test_tokenize();
    return 0;
}
