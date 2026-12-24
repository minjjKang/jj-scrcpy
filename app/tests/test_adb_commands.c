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
    // Each entry must occupy exactly one TSV line.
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

    // Backwards compatibility with unescaped legacy TSV lines.
    struct sc_custom_adb_cmd_list legacy = {0};
    assert(sc_adb_cmds_parse("# comment\r\n\nLegacy\tshell getprop ro.product.model\nno-tab\n", &legacy));
    assert(legacy.count == 1);
    assert(strcmp(legacy.items[0].name, "Legacy") == 0);
    assert(strcmp(legacy.items[0].command, "shell getprop ro.product.model") == 0);
    sc_adb_cmds_destroy(&legacy);
}

int
main(int argc, char *argv[]) {
    (void) argc;
    (void) argv;
    test_parse_serialize_multiline();
    return 0;
}
