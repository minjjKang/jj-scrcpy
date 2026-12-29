#include "common.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "sys/win/adb_commands.h"

static void
test_parse_serialize_multiline(void) {
    struct sc_custom_adb_cmd_list list = {0};
    assert(sc_adb_cmds_add(&list, "Screen Off", "adb shell input keyevent 26"));
    assert(sc_adb_cmds_add(&list, "화면 켜기 & 확인",
                           "echo line1\r\necho C:\\Users\\foo\tbar\r\nadb shell input keyevent 224\r\n"));
    assert(sc_adb_cmds_add(&list, "  Trimmed  ", "  \n  echo hi  \n  "));
    assert(list.count == 3);
    assert(!sc_adb_cmds_add(&list, "   ", "echo x"));
    assert(!sc_adb_cmds_add(&list, "EmptyCmd", "  \t\r\n "));

    char *serialized = sc_adb_cmds_serialize(&list);
    assert(serialized != NULL);
    size_t newlines = 0;
    for (const char *p = serialized; *p; ++p) {
        if (*p == '\n') {
            ++newlines;
        }
    }
    assert(newlines == 3);

    struct sc_custom_adb_cmd_list parsed = {0};
    assert(sc_adb_cmds_parse(serialized, &parsed));
    free(serialized);
    assert(parsed.count == 3);
    assert(strcmp(parsed.items[0].name, "Screen Off") == 0);
    assert(strcmp(parsed.items[0].command, "adb shell input keyevent 26") == 0);
    assert(strcmp(parsed.items[1].name, "화면 켜기 & 확인") == 0);
    assert(strcmp(parsed.items[1].command,
                  "echo line1\necho C:\\Users\\foo\tbar\nadb shell input keyevent 224") == 0);
    assert(strcmp(parsed.items[2].name, "Trimmed") == 0);
    assert(strcmp(parsed.items[2].command, "echo hi") == 0);

    assert(sc_adb_cmds_update(&parsed, 1, "Wake", "adb shell input keyevent 224"));
    assert(strcmp(parsed.items[1].name, "Wake") == 0);
    assert(sc_adb_cmds_remove(&parsed, 0));
    assert(parsed.count == 2);
    assert(strcmp(parsed.items[0].name, "Wake") == 0);
    assert(!sc_adb_cmds_remove(&parsed, 5));

    sc_adb_cmds_destroy(&parsed);
    sc_adb_cmds_destroy(&list);

    struct sc_custom_adb_cmd_list legacy = {0};
    assert(sc_adb_cmds_parse("# comment\r\n\nLegacy\tshell getprop ro.product.model\nno-tab\n", &legacy));
    assert(legacy.count == 1);
    assert(strcmp(legacy.items[0].name, "Legacy") == 0);
    assert(strcmp(legacy.items[0].command, "shell getprop ro.product.model") == 0);
    sc_adb_cmds_destroy(&legacy);

    assert(sc_adb_cmds_parse("Old\tadb -s %ANDROID_SERIAL% root\\necho %scrcpy_serial%\n",
                             &legacy));
    assert(legacy.count == 1);
    assert(!strcmp(legacy.items[0].command, "adb -s %dev% root\necho %dev%"));
    sc_adb_cmds_destroy(&legacy);
}

static void
test_add_device(void) {
    char *empty = sc_adb_cmds_add_device("");
    assert(empty && !*empty);
    free(empty);

    const char *input = "adb root\r\n  ADB.EXE\tshell echo 한글\n\n"
                        "echo adb root\nadb -s other root\nadb -d shell\n"
                        "adbhelper root\nadb";
    const char *expected = "adb -s %dev% root\r\n  ADB.EXE -s %dev%\tshell echo 한글\n\n"
                           "echo adb root\nadb -s other root\nadb -d shell\n"
                           "adbhelper root\nadb";
    char *updated = sc_adb_cmds_add_device(input);
    assert(updated && !strcmp(updated, expected));
    char *again = sc_adb_cmds_add_device(updated);
    assert(again && !strcmp(again, expected));
    free(again);
    free(updated);
}

static void
test_direct_adb_fast_path(void) {
    char **argv = NULL;
    size_t argc = 0;

    assert(sc_adb_cmds_parse_direct_adb("adb shell input keyevent 26", &argv, &argc));
    assert(argc == 4);
    assert(strcmp(argv[0], "shell") == 0);
    assert(strcmp(argv[3], "26") == 0);
    sc_adb_cmds_free_argv(argv, argc);

    assert(sc_adb_cmds_parse_direct_adb("ADB.EXE shell \"am start -n a/b\"", &argv, &argc));
    assert(argc == 2);
    assert(strcmp(argv[0], "shell") == 0);
    assert(strcmp(argv[1], "am start -n a/b") == 0);
    sc_adb_cmds_free_argv(argv, argc);

    // Must fall back to shell when metacharacters or non-adb commands are used.
    assert(!sc_adb_cmds_parse_direct_adb("adb shell ls | grep a", &argv, &argc));
    assert(!sc_adb_cmds_parse_direct_adb("adb shell echo %dev%", &argv, &argc));
    assert(!sc_adb_cmds_parse_direct_adb("adb shell ls > out.txt", &argv, &argc));
    assert(!sc_adb_cmds_parse_direct_adb("adb shell a && adb shell b", &argv, &argc));
    assert(!sc_adb_cmds_parse_direct_adb("echo hello", &argv, &argc));
    assert(!sc_adb_cmds_parse_direct_adb("adb", &argv, &argc));
    assert(!sc_adb_cmds_parse_direct_adb("adb shell \"unterminated", &argv, &argc));
}

static void
test_separators_and_pins(void) {
    struct sc_custom_adb_cmd_list list = {0};
    assert(sc_adb_cmds_add_ex(&list, "TopCmd", "adb shell ls", SC_CMD_PIN_TOP));
    assert(sc_adb_cmds_add(&list, "MidA", "echo a"));
    assert(sc_adb_cmds_insert_separator(&list, 2, SC_CMD_PIN_NONE));
    assert(sc_adb_cmds_add_ex(&list, "BotCmd", "echo bot", SC_CMD_PIN_BOTTOM));
    assert(sc_adb_cmds_insert_separator(&list, 99, SC_CMD_PIN_BOTTOM));
    assert(list.count == 5);
    assert(list.items[0].pin == SC_CMD_PIN_TOP);
    assert(list.items[2].kind == SC_CMD_KIND_SEPARATOR);
    assert(list.items[2].pin == SC_CMD_PIN_NONE);
    assert(list.items[3].pin == SC_CMD_PIN_BOTTOM);
    assert(list.items[4].kind == SC_CMD_KIND_SEPARATOR);
    assert(list.items[4].pin == SC_CMD_PIN_BOTTOM);

    // Update preserves pin and rejects separator.
    assert(sc_adb_cmds_update(&list, 0, "TopRenamed", "adb shell pwd"));
    assert(list.items[0].pin == SC_CMD_PIN_TOP);
    assert(!sc_adb_cmds_update(&list, 2, "Bad", "echo no"));

    // Set pin & move.
    assert(sc_adb_cmds_set_pin(&list, 1, SC_CMD_PIN_TOP));
    assert(list.items[1].pin == SC_CMD_PIN_TOP);
    assert(!sc_adb_cmds_set_pin(&list, 10, SC_CMD_PIN_TOP));
    assert(!sc_adb_cmds_set_pin(&list, 1, (enum sc_cmd_pin) 99));

    assert(sc_adb_cmds_move(&list, 3, 1));
    assert(strcmp(list.items[1].name, "BotCmd") == 0);
    assert(strcmp(list.items[2].name, "MidA") == 0);
    assert(!sc_adb_cmds_move(&list, 0, 9));

    char *ser = sc_adb_cmds_serialize(&list);
    assert(ser != NULL);
    struct sc_custom_adb_cmd_list parsed = {0};
    assert(sc_adb_cmds_parse(ser, &parsed));
    free(ser);
    assert(parsed.count == list.count);
    for (size_t i = 0; i < list.count; ++i) {
        assert(parsed.items[i].kind == list.items[i].kind);
        assert(parsed.items[i].pin == list.items[i].pin);
        if (list.items[i].kind == SC_CMD_KIND_COMMAND) {
            assert(strcmp(parsed.items[i].name, list.items[i].name) == 0);
            assert(strcmp(parsed.items[i].command, list.items[i].command) == 0);
        }
    }
    sc_adb_cmds_destroy(&parsed);
    sc_adb_cmds_destroy(&list);

    // Mixed legacy + new + invalid tag lines.
    struct sc_custom_adb_cmd_list mixed = {0};
    const char *raw =
        "@cmd:top\tPower\tadb shell input keyevent 26\n"
        "@sep:mid\t---\t\n"
        "@sep:bottom\n"
        "@cmd:badpin\tSkip\techo nope\n"
        "@cmd:mid\tNoTab\n"
        "LegacyCmd\techo old\n";
    assert(sc_adb_cmds_parse(raw, &mixed));
    assert(mixed.count == 4);
    assert(mixed.items[0].kind == SC_CMD_KIND_COMMAND);
    assert(mixed.items[0].pin == SC_CMD_PIN_TOP);
    assert(strcmp(mixed.items[0].name, "Power") == 0);
    assert(mixed.items[1].kind == SC_CMD_KIND_SEPARATOR);
    assert(mixed.items[1].pin == SC_CMD_PIN_NONE);
    assert(mixed.items[2].kind == SC_CMD_KIND_SEPARATOR);
    assert(mixed.items[2].pin == SC_CMD_PIN_BOTTOM);
    assert(mixed.items[3].kind == SC_CMD_KIND_COMMAND);
    assert(mixed.items[3].pin == SC_CMD_PIN_NONE);
    assert(strcmp(mixed.items[3].name, "LegacyCmd") == 0);
    sc_adb_cmds_destroy(&mixed);
}

static void
test_panel_reorder(void) {
    struct sc_custom_adb_cmd_list list = {0};
    assert(sc_adb_cmds_add(&list, "A", "echo a"));
    assert(sc_adb_cmds_add_ex(&list, "Top", "echo t", SC_CMD_PIN_TOP));
    assert(sc_adb_cmds_add(&list, "B", "echo b"));
    assert(sc_adb_cmds_insert_separator(&list, 3, SC_CMD_PIN_NONE));
    assert(sc_adb_cmds_add_ex(&list, "Bottom", "echo z", SC_CMD_PIN_BOTTOM));

    // Both halves of A and the gap before B are the same visual position.
    assert(!sc_adb_cmds_reorder(&list, 0, 0, SC_CMD_PIN_NONE));
    assert(!sc_adb_cmds_reorder(&list, 0, 1, SC_CMD_PIN_NONE));
    assert(!sc_adb_cmds_reorder(&list, 0, 2, SC_CMD_PIN_NONE));
    assert(!sc_adb_cmds_reorder(&list, 5, 0, SC_CMD_PIN_NONE));
    assert(!sc_adb_cmds_reorder(&list, 0, 6, SC_CMD_PIN_NONE));
    assert(!sc_adb_cmds_reorder(&list, 0, 2, (enum sc_cmd_pin) 99));
    assert(sc_adb_cmds_reorder(&list, 0, 4, SC_CMD_PIN_NONE));
    assert(!strcmp(list.items[1].name, "B"));
    assert(list.items[2].kind == SC_CMD_KIND_SEPARATOR);
    assert(!strcmp(list.items[3].name, "A"));
    assert(sc_adb_cmds_reorder(&list, 2, 1, SC_CMD_PIN_NONE));
    assert(list.items[1].kind == SC_CMD_KIND_SEPARATOR);
    assert(sc_adb_cmds_reorder(&list, 2, 0, SC_CMD_PIN_TOP));
    assert(sc_adb_cmds_reorder(&list, 3, list.count, SC_CMD_PIN_BOTTOM));

    char *data = sc_adb_cmds_serialize(&list);
    assert(data);
    struct sc_custom_adb_cmd_list saved = {0};
    assert(sc_adb_cmds_parse(data, &saved));
    assert(saved.count == 5);
    assert(!strcmp(saved.items[0].name, "B"));
    assert(saved.items[0].pin == SC_CMD_PIN_TOP);
    assert(!strcmp(saved.items[1].name, "Top"));
    assert(saved.items[2].kind == SC_CMD_KIND_SEPARATOR);
    assert(!strcmp(saved.items[3].name, "Bottom"));
    assert(!strcmp(saved.items[4].command, "echo a"));
    assert(saved.items[4].pin == SC_CMD_PIN_BOTTOM);
    free(data);
    sc_adb_cmds_destroy(&saved);
    sc_adb_cmds_destroy(&list);
}

static void
test_options(void) {
    for (unsigned flags = 0; flags < 8; ++flags) {
        struct sc_custom_adb_cmd_list list = {0};
        assert(sc_adb_cmds_add_ex(&list, "a", "echo a", SC_CMD_PIN_TOP));
        list.items[0].options = flags;
        list.items[0].target = SC_TARGET_POWERSHELL;
        assert(sc_adb_cmds_update(&list, 0, "b", "echo b"));
        char *data = sc_adb_cmds_serialize(&list);
        sc_adb_cmds_destroy(&list);
        assert(data && sc_adb_cmds_parse(data, &list));
        assert(list.count == 1 && list.items[0].options == flags);
        assert(list.items[0].pin == SC_CMD_PIN_TOP);
        assert(list.items[0].target == SC_TARGET_POWERSHELL);
        free(data);
        sc_adb_cmds_destroy(&list);
    }
    assert(sc_adb_cmd_enabled(SC_CMD_DOUBLE_CHECK, false, false));
    assert(!sc_adb_cmd_enabled(SC_CMD_DEVICE_REQUIRED, false, false));
    assert(sc_adb_cmd_enabled(SC_CMD_DEVICE_REQUIRED, true, false));
    assert(!sc_adb_cmd_enabled(SC_CMD_ROOT_REQUIRED, false, true));
    assert(!sc_adb_cmd_enabled(SC_CMD_ROOT_REQUIRED, true, false));
    assert(sc_adb_cmd_enabled(SC_CMD_ROOT_REQUIRED, true, true));
}

static void
test_targets(void) {
    struct sc_custom_adb_cmd_list list;
    assert(sc_adb_cmds_parse("old\techo hello\n@cmd:ps:top\tps\t$env:dev\n"
                             "@cmd:serial:bottom\tport\t%ANDROID_SERIAL%\n"
                             "@cmd:unknown:top\tbad\tignored\n", &list));
    assert(list.count == 3);
    assert(list.items[0].target == SC_TARGET_CMD);
    assert(!list.items[0].options && !list.items[1].options);
    char *data = sc_adb_cmds_serialize(&list);
    sc_adb_cmds_destroy(&list);
    assert(data && sc_adb_cmds_parse(data, &list));
    assert(list.count == 3);
    assert(list.items[1].target == SC_TARGET_POWERSHELL);
    assert(list.items[2].target == SC_TARGET_SERIAL);
    assert(!strcmp(list.items[2].command, "%ANDROID_SERIAL%"));
    free(data);
    sc_adb_cmds_destroy(&list);
}

int
main(int argc, char *argv[]) {
    (void) argc;
    (void) argv;
    test_parse_serialize_multiline();
    test_targets();
    test_options();
    test_add_device();
    test_direct_adb_fast_path();
    test_separators_and_pins();
    test_panel_reorder();
    return 0;
}
