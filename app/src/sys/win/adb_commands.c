#include "adb_commands.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
# include <winsock2.h>
# include <windows.h>
# include <stdatomic.h>
# ifndef SC_TEST
#  include "events.h"
# endif
# include "util/log.h"
# include "util/str.h"
# include "util/strbuf.h"
#else
# include "util/strbuf.h"
#endif

#define SC_ADB_CMD_TIMEOUT_MS 30000
#define SC_ADB_MAX_CONCURRENT 32

static void
trim_name(char *dst, size_t dst_size, const char *src) {
    if (!dst || !dst_size) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    while (*src == ' ' || *src == '\t' || *src == '\r' || *src == '\n') {
        ++src;
    }
    size_t n = 0;
    while (*src && n + 1 < dst_size) {
        char ch = *src++;
        if (ch == '\t' || ch == '\r' || ch == '\n') {
            ch = ' ';
        }
        dst[n++] = ch;
    }
    while (n > 0 && dst[n - 1] == ' ') {
        --n;
    }
    dst[n] = '\0';
}

static bool
normalize_command(char *dst, size_t dst_size, const char *src) {
    if (!dst || !dst_size) {
        return false;
    }
    dst[0] = '\0';
    if (!src) {
        return false;
    }
    while (*src == ' ' || *src == '\t' || *src == '\r' || *src == '\n') {
        ++src;
    }
    size_t n = 0;
    while (*src) {
        char ch = *src++;
        if (ch == '\r') {
            if (*src == '\n') {
                ++src;
            }
            ch = '\n';
        }
        if (n + 1 >= dst_size) {
            return false;
        }
        dst[n++] = ch;
    }
    while (n > 0 && (dst[n - 1] == ' ' || dst[n - 1] == '\t'
            || dst[n - 1] == '\n')) {
        --n;
    }
    dst[n] = '\0';
    return n > 0;
}

static bool
str_ieq(const char *a, const char *b) {
    while (*a && *b) {
        if (tolower((unsigned char) *a) != tolower((unsigned char) *b)) {
            return false;
        }
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

static bool
append_escaped(struct sc_strbuf *buf, const char *s) {
    while (*s) {
        char ch = *s++;
        if (ch == '\\') {
            if (!sc_strbuf_append_str(buf, "\\\\")) {
                return false;
            }
        } else if (ch == '\n') {
            if (!sc_strbuf_append_str(buf, "\\n")) {
                return false;
            }
        } else if (ch == '\t') {
            if (!sc_strbuf_append_str(buf, "\\t")) {
                return false;
            }
        } else if (ch == '\r') {
            continue;
        } else {
            if (!sc_strbuf_append_char(buf, ch)) {
                return false;
            }
        }
    }
    return true;
}

static void
unescape_field(char *dst, size_t dst_size, const char *src,
               size_t src_len, bool migrate) {
    size_t i = 0, n = 0;
    while (i < src_len && n + 1 < dst_size) {
        // Migrate old device placeholders when reading saved commands.
        if (migrate && src[i] == '%' && dst_size - n > 5) {
            size_t left = src_len - i;
            if (left >= 16 && !strncasecmp(src + i, "%ANDROID_SERIAL%", 16)) {
                i += 16;
            } else if (left >= 15 && !strncasecmp(src + i, "%SCRCPY_SERIAL%", 15)) {
                i += 15;
            } else {
                dst[n++] = src[i++];
                continue;
            }
            memcpy(dst + n, "%dev%", 5);
            n += 5;
            continue;
        }
        char ch = src[i++];
        if (ch == '\\' && i < src_len) {
            char next = src[i];
            if (next == 'n') {
                ch = '\n';
                ++i;
            } else if (next == 't') {
                ch = '\t';
                ++i;
            } else if (next == '\\') {
                ch = '\\';
                ++i;
            }
        }
        dst[n++] = ch;
    }
    dst[n] = '\0';
}

void
sc_adb_cmds_destroy(struct sc_custom_adb_cmd_list *list) {
    if (!list) {
        return;
    }
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

static bool
valid_pin(enum sc_cmd_pin pin) {
    return pin == SC_CMD_PIN_NONE || pin == SC_CMD_PIN_TOP
        || pin == SC_CMD_PIN_BOTTOM;
}

static const char *
pin_to_str(enum sc_cmd_pin pin) {
    if (pin == SC_CMD_PIN_TOP) {
        return "top";
    }
    if (pin == SC_CMD_PIN_BOTTOM) {
        return "bottom";
    }
    return "mid";
}

static bool
parse_pin(const char *s, size_t len, enum sc_cmd_pin *out) {
    if (len == 3 && memcmp(s, "mid", 3) == 0) {
        *out = SC_CMD_PIN_NONE;
        return true;
    }
    if (len == 3 && memcmp(s, "top", 3) == 0) {
        *out = SC_CMD_PIN_TOP;
        return true;
    }
    if (len == 6 && memcmp(s, "bottom", 6) == 0) {
        *out = SC_CMD_PIN_BOTTOM;
        return true;
    }
    return false;
}

static bool
ensure_cap(struct sc_custom_adb_cmd_list *list) {
    if (list->count < list->cap) {
        return true;
    }
    size_t new_cap = list->cap ? list->cap * 2 : 8;
    struct sc_custom_adb_cmd *next =
        realloc(list->items, new_cap * sizeof(*next));
    if (!next) {
        return false;
    }
    list->items = next;
    list->cap = new_cap;
    return true;
}

bool
sc_adb_cmd_enabled(unsigned options, bool online, bool rooted) {
    if (options & SC_CMD_ROOT_REQUIRED) {
        return online && rooted;
    }
    return !(options & SC_CMD_DEVICE_REQUIRED) || online;
}

bool
sc_adb_cmds_add_ex(struct sc_custom_adb_cmd_list *list, const char *name,
                   const char *command, enum sc_cmd_pin pin) {
    if (!list || !name || !command || !valid_pin(pin)) {
        return false;
    }
    struct sc_custom_adb_cmd item = {
        .kind = SC_CMD_KIND_COMMAND,
        .pin = pin,
    };
    trim_name(item.name, sizeof(item.name), name);
    if (!*item.name || !normalize_command(item.command, sizeof(item.command),
                                          command)) {
        return false;
    }
    if (!ensure_cap(list)) {
        return false;
    }
    list->items[list->count++] = item;
    return true;
}

bool
sc_adb_cmds_add(struct sc_custom_adb_cmd_list *list, const char *name,
                const char *command) {
    return sc_adb_cmds_add_ex(list, name, command, SC_CMD_PIN_NONE);
}

bool
sc_adb_cmds_insert_separator(struct sc_custom_adb_cmd_list *list,
                             size_t insert_at, enum sc_cmd_pin pin) {
    if (!list || !valid_pin(pin)) {
        return false;
    }
    if (insert_at > list->count) {
        insert_at = list->count;
    }
    if (!ensure_cap(list)) {
        return false;
    }
    if (insert_at < list->count) {
        memmove(&list->items[insert_at + 1], &list->items[insert_at],
                (list->count - insert_at) * sizeof(*list->items));
    }
    struct sc_custom_adb_cmd sep = {
        .kind = SC_CMD_KIND_SEPARATOR,
        .pin = pin,
    };
    strcpy(sep.name, "---");
    list->items[insert_at] = sep;
    ++list->count;
    return true;
}

bool
sc_adb_cmds_update(struct sc_custom_adb_cmd_list *list, size_t index,
                   const char *name, const char *command) {
    if (!list || index >= list->count || !name || !command) {
        return false;
    }
    if (list->items[index].kind == SC_CMD_KIND_SEPARATOR) {
        return false;
    }
    struct sc_custom_adb_cmd item = {
        .kind = SC_CMD_KIND_COMMAND,
        .pin = list->items[index].pin,
        .target = list->items[index].target,
        .options = list->items[index].options,
    };
    trim_name(item.name, sizeof(item.name), name);
    if (!*item.name || !normalize_command(item.command, sizeof(item.command),
                                          command)) {
        return false;
    }
    list->items[index] = item;
    return true;
}

bool
sc_adb_cmds_set_pin(struct sc_custom_adb_cmd_list *list, size_t index,
                    enum sc_cmd_pin pin) {
    if (!list || index >= list->count || !valid_pin(pin)) {
        return false;
    }
    list->items[index].pin = pin;
    return true;
}

bool
sc_adb_cmds_move(struct sc_custom_adb_cmd_list *list, size_t from, size_t to) {
    if (!list || from >= list->count || to >= list->count) {
        return false;
    }
    if (from == to) {
        return true;
    }
    struct sc_custom_adb_cmd tmp = list->items[from];
    if (from < to) {
        memmove(&list->items[from], &list->items[from + 1],
                (to - from) * sizeof(*list->items));
    } else {
        memmove(&list->items[to + 1], &list->items[to],
                (from - to) * sizeof(*list->items));
    }
    list->items[to] = tmp;
    return true;
}

bool
sc_adb_cmds_reorder(struct sc_custom_adb_cmd_list *list, size_t from,
                    size_t slot, enum sc_cmd_pin pin) {
    if (!list || from >= list->count || slot > list->count || !valid_pin(pin)) {
        return false;
    }
    if (list->items[from].pin == pin) {
        // The saved list can interleave items from all three panel regions.
        size_t first = slot < from ? slot : from + 1;
        size_t end = slot < from ? from : slot;
        while (first < end && list->items[first].pin != pin) {
            ++first;
        }
        if (first >= end) {
            return false;
        }
    }
    size_t to = slot > from ? slot - 1 : slot;
    if (!sc_adb_cmds_move(list, from, to)) {
        return false;
    }
    list->items[to].pin = pin;
    return true;
}

bool
sc_adb_cmds_remove(struct sc_custom_adb_cmd_list *list, size_t index) {
    if (!list || index >= list->count) {
        return false;
    }
    if (index + 1 < list->count) {
        memmove(&list->items[index], &list->items[index + 1],
                (list->count - index - 1) * sizeof(*list->items));
    }
    --list->count;
    return true;
}

bool
sc_adb_cmds_parse(const char *text, struct sc_custom_adb_cmd_list *out) {
    if (!out) {
        return false;
    }
    *out = (struct sc_custom_adb_cmd_list) {0};
    if (!text || !*text) {
        return true;
    }
    const char *p = text;
    while (*p) {
        const char *line = p;
        while (*p && *p != '\n' && *p != '\r') {
            ++p;
        }
        size_t len = (size_t) (p - line);
        while (*p == '\n' || *p == '\r') {
            ++p;
        }
        if (!len || line[0] == '#') {
            continue;
        }
        if (len >= 5 && memcmp(line, "@sep:", 5) == 0) {
            const char *tag = line + 5;
            size_t rem = len - 5;
            const char *tab = memchr(tag, '\t', rem);
            size_t pin_len = tab ? (size_t) (tab - tag) : rem;
            enum sc_cmd_pin pin = SC_CMD_PIN_NONE;
            if (parse_pin(tag, pin_len, &pin)) {
                sc_adb_cmds_insert_separator(out, out->count, pin);
            }
            continue;
        }
        if (len >= 5 && memcmp(line, "@cmd:", 5) == 0) {
            const char *tag = line + 5;
            size_t rem = len - 5;
            const char *tab1 = memchr(tag, '\t', rem);
            if (!tab1) {
                continue;
            }
            enum sc_cmd_target target = SC_TARGET_CMD;
            if (tab1 - tag >= 3 && !memcmp(tag, "ps:", 3)) {
                target = SC_TARGET_POWERSHELL;
                tag += 3;
            } else if (tab1 - tag >= 7 && !memcmp(tag, "serial:", 7)) {
                target = SC_TARGET_SERIAL;
                tag += 7;
            }
            // Optional bit mask between the target and pin, e.g. @cmd:ps:5:top.
            unsigned options = 0;
            if (tab1 - tag >= 2 && tag[0] >= '0' && tag[0] <= '7'
                    && tag[1] == ':') {
                options = tag[0] - '0';
                tag += 2;
            }
            size_t pin_len = (size_t) (tab1 - tag);
            enum sc_cmd_pin pin = SC_CMD_PIN_NONE;
            if (!parse_pin(tag, pin_len, &pin)) {
                continue;
            }
            const char *name_p = tab1 + 1;
            size_t after_pin = len - (size_t) (name_p - line);
            const char *tab2 = memchr(name_p, '\t', after_pin);
            if (!tab2) {
                continue;
            }
            size_t name_len = (size_t) (tab2 - name_p);
            size_t raw_cmd_len = after_pin - name_len - 1;
            char name[128];
            char cmd[4096];
            if (name_len >= sizeof(name)) {
                name_len = sizeof(name) - 1;
            }
            memcpy(name, name_p, name_len);
            name[name_len] = '\0';
            unescape_field(cmd, sizeof(cmd), tab2 + 1, raw_cmd_len,
                           target == SC_TARGET_CMD);
            if (sc_adb_cmds_add_ex(out, name, cmd, pin)) {
                out->items[out->count - 1].target = target;
                out->items[out->count - 1].options = options;
            }
            continue;
        }
        // Legacy 2-column format: <name>\t<escaped_cmd>
        const char *tab = memchr(line, '\t', len);
        if (!tab) {
            continue;
        }
        size_t name_len = (size_t) (tab - line);
        size_t raw_cmd_len = len - name_len - 1;
        char name[128];
        char cmd[4096];
        if (name_len >= sizeof(name)) {
            name_len = sizeof(name) - 1;
        }
        memcpy(name, line, name_len);
        name[name_len] = '\0';
        unescape_field(cmd, sizeof(cmd), tab + 1, raw_cmd_len, true);
        sc_adb_cmds_add_ex(out, name, cmd, SC_CMD_PIN_NONE);
    }
    return true;
}

char *
sc_adb_cmds_serialize(const struct sc_custom_adb_cmd_list *list) {
    if (!list) {
        return NULL;
    }
    struct sc_strbuf buf;
    if (!sc_strbuf_init(&buf, 256)) {
        return NULL;
    }
    for (size_t i = 0; i < list->count; ++i) {
        const struct sc_custom_adb_cmd *it = &list->items[i];
        const char *pin = pin_to_str(it->pin);
        if (it->kind == SC_CMD_KIND_SEPARATOR) {
            if (!sc_strbuf_append_str(&buf, "@sep:")
                    || !sc_strbuf_append_str(&buf, pin)
                    || !sc_strbuf_append_str(&buf, "\t---\t\n")) {
                free(buf.s);
                return NULL;
            }
            continue;
        }
        char name[128];
        char cmd[4096];
        trim_name(name, sizeof(name), it->name);
        if (!*name || !normalize_command(cmd, sizeof(cmd), it->command)) {
            continue;
        }
        const char *prefix = it->target == SC_TARGET_POWERSHELL ? "@cmd:ps:"
                           : it->target == SC_TARGET_SERIAL ? "@cmd:serial:"
                           : "@cmd:";
        char options[] = {(char) ('0' + it->options), ':', '\0'};
        if (!sc_strbuf_append_str(&buf, prefix)
                || (it->options && !sc_strbuf_append_str(&buf, options))
                || !sc_strbuf_append_str(&buf, pin)
                || !sc_strbuf_append_char(&buf, '\t')
                || !sc_strbuf_append_str(&buf, name)
                || !sc_strbuf_append_char(&buf, '\t')
                || !append_escaped(&buf, cmd)
                || !sc_strbuf_append_char(&buf, '\n')) {
            free(buf.s);
            return NULL;
        }
    }
    return buf.s;
}

char *
sc_adb_cmds_add_device(const char *text) {
    if (!*text) {
        return strdup("");
    }
    struct sc_strbuf out;
    if (!sc_strbuf_init(&out, strlen(text) + 1)) {
        return NULL;
    }
    const char *rest = text;
    for (const char *line = text; *line; ) {
        const char *start = line + strspn(line, " \t");
        size_t len = strcspn(start, " \t\r\n");
        const char *end = start + len;
        line = end + strcspn(end, "\r\n");
        line += strspn(line, "\r\n");
        if (len != 3 && len != 7) {
            continue;
        }
        char exe[8] = {0};
        memcpy(exe, start, len);
        if (!str_ieq(exe, "adb") && !str_ieq(exe, "adb.exe")) {
            continue;
        }
        // Leave existing global options (including device selectors) intact.
        const char *arg = end + strspn(end, " \t");
        if (!isalpha((unsigned char) *arg)) {
            continue;
        }
        if (!sc_strbuf_append(&out, rest, end - rest)
                || !sc_strbuf_append_str(&out, " -s %dev%")) {
            free(out.s);
            return NULL;
        }
        rest = end;
    }
    if (!sc_strbuf_append_str(&out, rest)) {
        free(out.s);
        return NULL;
    }
    return out.s;
}

void
sc_adb_cmds_free_argv(char **argv, size_t argc) {
    if (!argv) {
        return;
    }
    for (size_t i = 0; i < argc; ++i) {
        free(argv[i]);
    }
    free(argv);
}

bool
sc_adb_cmds_parse_direct_adb(const char *line, char ***out_argv,
                             size_t *out_argc) {
    if (!line || !out_argv || !out_argc) {
        return false;
    }
    *out_argv = NULL;
    *out_argc = 0;

    // Reject any cmd.exe shell metacharacter anywhere on the line.
    for (const char *s = line; *s; ++s) {
        switch (*s) {
            case '|': case '&': case '>': case '<':
            case '%': case '^': case ';': case '\r': case '\n':
                return false;
            default:
                break;
        }
    }

    char **argv = NULL;
    size_t argc = 0, cap = 0;
    const char *p = line;

    while (*p) {
        while (*p == ' ' || *p == '\t') {
            ++p;
        }
        if (!*p) {
            break;
        }
        struct sc_strbuf tok;
        if (!sc_strbuf_init(&tok, 32)) {
            goto fail;
        }
        char quote = 0;
        while (*p) {
            char ch = *p;
            if (!quote && (ch == ' ' || ch == '\t')) {
                break;
            }
            if (quote) {
                if (ch == quote) {
                    quote = 0;
                    ++p;
                    continue;
                }
                if (ch == '\\' && quote == '"'
                        && (p[1] == '"' || p[1] == '\\')) {
                    ++p;
                    ch = *p;
                }
            } else if (ch == '"' || ch == '\'') {
                quote = ch;
                ++p;
                continue;
            } else if (ch == '\\'
                    && (p[1] == '"' || p[1] == '\'' || p[1] == '\\')) {
                ++p;
                ch = *p;
            }
            if (!sc_strbuf_append_char(&tok, ch)) {
                free(tok.s);
                goto fail;
            }
            ++p;
        }
        if (quote) {
            free(tok.s);
            goto fail;
        }
        if (argc == cap) {
            size_t new_cap = cap ? cap * 2 : 8;
            char **next = realloc(argv, new_cap * sizeof(*next));
            if (!next) {
                free(tok.s);
                goto fail;
            }
            argv = next;
            cap = new_cap;
        }
        argv[argc++] = tok.s;
    }

    if (argc < 2 || (!str_ieq(argv[0], "adb") && !str_ieq(argv[0], "adb.exe"))) {
        goto fail;
    }
    free(argv[0]);
    memmove(&argv[0], &argv[1], (argc - 1) * sizeof(*argv));
    --argc;

    *out_argv = argv;
    *out_argc = argc;
    return true;

fail:
    sc_adb_cmds_free_argv(argv, argc);
    return false;
}

#ifdef _WIN32

static bool
get_storage_paths(wchar_t dir_out[MAX_PATH], wchar_t file_out[MAX_PATH]) {
    wchar_t base[MAX_PATH];
    DWORD len = GetEnvironmentVariableW(L"APPDATA", base, MAX_PATH);
    if (!len || len >= MAX_PATH - 48) {
        return false;
    }
    int dn = swprintf(dir_out, MAX_PATH, L"%ls\\jj-scrcpy", base);
    int fn = swprintf(file_out, MAX_PATH, L"%ls\\jj-scrcpy\\commands.tsv", base);
    return dn > 0 && dn < MAX_PATH && fn > 0 && fn < MAX_PATH;
}

bool
sc_adb_cmds_load(struct sc_custom_adb_cmd_list *out) {
    if (!out) {
        return false;
    }
    *out = (struct sc_custom_adb_cmd_list) {0};
    wchar_t dir[MAX_PATH], file_path[MAX_PATH];
    if (!get_storage_paths(dir, file_path)) {
        return false;
    }
    HANDLE f = CreateFileW(file_path, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        return true;
    }
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(f, &sz) || sz.QuadPart < 0 || sz.QuadPart > 1024 * 1024) {
        CloseHandle(f);
        return false;
    }
    size_t len = (size_t) sz.QuadPart;
    char *buf = malloc(len + 1);
    if (!buf) {
        CloseHandle(f);
        return false;
    }
    DWORD total = 0;
    while (total < len) {
        DWORD read = 0;
        if (!ReadFile(f, buf + total, (DWORD) (len - total), &read, NULL)) {
            free(buf);
            CloseHandle(f);
            return false;
        }
        if (!read) {
            break;
        }
        total += read;
    }
    CloseHandle(f);
    buf[total] = '\0';
    bool ok = sc_adb_cmds_parse(buf, out);
    free(buf);
    return ok;
}

bool
sc_adb_cmds_save(const struct sc_custom_adb_cmd_list *list) {
    wchar_t dir[MAX_PATH], file_path[MAX_PATH], tmp_path[MAX_PATH];
    if (!get_storage_paths(dir, file_path)) {
        return false;
    }
    int tn = swprintf(tmp_path, MAX_PATH, L"%ls.tmp", file_path);
    if (tn <= 0 || tn >= MAX_PATH) {
        return false;
    }
    CreateDirectoryW(dir, NULL);
    char *data = sc_adb_cmds_serialize(list);
    if (!data) {
        return false;
    }
    size_t len = strlen(data);
    HANDLE f = CreateFileW(tmp_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        free(data);
        return false;
    }
    DWORD written = 0;
    bool ok = (len == 0)
           || (WriteFile(f, data, (DWORD) len, &written, NULL) && written == len);
    free(data);
    CloseHandle(f);
    if (!ok) {
        DeleteFileW(tmp_path);
        return false;
    }
    if (!MoveFileExW(tmp_path, file_path,
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp_path);
        return false;
    }
    return true;
}

#ifndef SC_TEST

struct cmd_job {
    uint32_t window_id;
    char serial[128];
    char name[128];
    char command[4096];
};

struct pipe_reader {
    HANDLE pipe;
    char *buf;
    size_t cap;
    size_t len;
};

static SRWLOCK cmd_lock = SRWLOCK_INIT;
static HANDLE active_threads[SC_ADB_MAX_CONCURRENT];
static size_t active_count = 0;
static atomic_bool cmd_cancel = false;

static DWORD WINAPI
pipe_reader_proc(LPVOID arg) {
    struct pipe_reader *r = arg;
    char tmp[512];
    for (;;) {
        DWORD read = 0;
        if (!ReadFile(r->pipe, tmp, sizeof(tmp), &read, NULL) || !read) {
            break;
        }
        if (r->len + 1 < r->cap) {
            size_t avail = r->cap - r->len - 1;
            size_t copy = read < avail ? read : avail;
            memcpy(r->buf + r->len, tmp, copy);
            r->len += copy;
            r->buf[r->len] = '\0';
        }
    }
    return 0;
}

static void
trim_trailing_ws(char *buf, size_t *len) {
    while (*len > 0 && (buf[*len - 1] == '\r'
            || buf[*len - 1] == '\n' || buf[*len - 1] == ' ')) {
        buf[--(*len)] = '\0';
    }
}

static void
append_output(char *dst, size_t dst_size, const char *src, const char *label) {
    if (!src || !*src) {
        return;
    }
    size_t cur = strlen(dst);
    if (cur + 1 >= dst_size) {
        return;
    }
    if (cur > 0) {
        snprintf(dst + cur, dst_size - cur, "\n%s%s", label ? label : "", src);
    } else {
        snprintf(dst, dst_size, "%s%s", label ? label : "", src);
    }
}

static bool
env_key_matches(const wchar_t *entry, const wchar_t *key) {
    size_t klen = wcslen(key);
    return _wcsnicmp(entry, key, klen) == 0 && entry[klen] == L'=';
}

static bool
wbuf_append(wchar_t **buf, size_t *len, size_t *cap, const wchar_t *s, size_t n) {
    if (*len + n + 2 > *cap) {
        size_t next_cap = *cap ? *cap * 2 : 1024;
        while (next_cap < *len + n + 2) {
            next_cap *= 2;
        }
        wchar_t *next = realloc(*buf, next_cap * sizeof(wchar_t));
        if (!next) {
            return false;
        }
        *buf = next;
        *cap = next_cap;
    }
    if (n) {
        memcpy(*buf + *len, s, n * sizeof(wchar_t));
        *len += n;
    }
    (*buf)[*len] = L'\0';
    return true;
}

static void
get_exe_dir(wchar_t exe_dir[MAX_PATH]) {
    exe_dir[0] = L'\0';
    DWORD elen = GetModuleFileNameW(NULL, exe_dir, MAX_PATH);
    if (elen && elen < MAX_PATH) {
        wchar_t *slash = wcsrchr(exe_dir, L'\\');
        if (slash) {
            *slash = L'\0';
        }
    } else {
        exe_dir[0] = L'\0';
    }
}

wchar_t *
sc_adb_cmds_environment(const char *serial) {
    wchar_t exe_dir[MAX_PATH];
    get_exe_dir(exe_dir);

    wchar_t *wserial = (serial && *serial) ? sc_str_to_wchars(serial) : NULL;
    wchar_t *env_src = GetEnvironmentStringsW();
    if (!env_src) {
        free(wserial);
        return NULL;
    }

    wchar_t *out = NULL;
    size_t len = 0, cap = 0;
    bool path_written = false;

    for (const wchar_t *p = env_src; *p; p += wcslen(p) + 1) {
        if (env_key_matches(p, L"ANDROID_SERIAL")
                || env_key_matches(p, L"SCRCPY_SERIAL")
                || env_key_matches(p, L"dev")) {
            continue;
        }
        if (env_key_matches(p, L"PATH") && *exe_dir) {
            const wchar_t *val = wcschr(p, L'=') + 1;
            if (!wbuf_append(&out, &len, &cap, L"PATH=", 5)
                    || !wbuf_append(&out, &len, &cap, exe_dir, wcslen(exe_dir))
                    || !wbuf_append(&out, &len, &cap, L";", 1)
                    || !wbuf_append(&out, &len, &cap, val, wcslen(val))
                    || !wbuf_append(&out, &len, &cap, L"\0", 1)) {
                goto fail;
            }
            path_written = true;
            continue;
        }
        if (!wbuf_append(&out, &len, &cap, p, wcslen(p))
                || !wbuf_append(&out, &len, &cap, L"\0", 1)) {
            goto fail;
        }
    }
    if (!path_written && *exe_dir) {
        if (!wbuf_append(&out, &len, &cap, L"PATH=", 5)
                || !wbuf_append(&out, &len, &cap, exe_dir, wcslen(exe_dir))
                || !wbuf_append(&out, &len, &cap, L"\0", 1)) {
            goto fail;
        }
    }
    if (wserial && *wserial) {
        if (!wbuf_append(&out, &len, &cap, L"ANDROID_SERIAL=", 15)
                || !wbuf_append(&out, &len, &cap, wserial, wcslen(wserial))
                || !wbuf_append(&out, &len, &cap, L"\0", 1)
                || !wbuf_append(&out, &len, &cap, L"dev=", 4)
                || !wbuf_append(&out, &len, &cap, wserial, wcslen(wserial))
                || !wbuf_append(&out, &len, &cap, L"\0", 1)) {
            goto fail;
        }
    }
    if (!wbuf_append(&out, &len, &cap, L"\0", 1)) {
        goto fail;
    }
    FreeEnvironmentStringsW(env_src);
    free(wserial);
    return out;

fail:
    FreeEnvironmentStringsW(env_src);
    free(wserial);
    free(out);
    return NULL;
}

static bool
has_non_ascii(const char *s) {
    for (const unsigned char *p = (const unsigned char *) s; *p; ++p) {
        if (*p >= 0x80u) {
            return true;
        }
    }
    return false;
}

static bool
write_script_file(const char *command, wchar_t out_path[MAX_PATH]) {
    wchar_t temp_dir[MAX_PATH];
    DWORD tlen = GetTempPathW(MAX_PATH, temp_dir);
    if (!tlen || tlen >= MAX_PATH - 64) {
        return false;
    }
    int n = swprintf(out_path, MAX_PATH, L"%lsjj-scrcpy-cmd-%lu-%lu-%llu.cmd",
                     temp_dir, (unsigned long) GetCurrentProcessId(),
                     (unsigned long) GetCurrentThreadId(),
                     (unsigned long long) GetTickCount64());
    if (n <= 0 || n >= MAX_PATH) {
        return false;
    }
    struct sc_strbuf body;
    if (!sc_strbuf_init(&body, strlen(command) + 64)) {
        return false;
    }
    bool ok = sc_strbuf_append_str(&body, "@echo off\r\n");
    if (ok && has_non_ascii(command)) {
        ok = sc_strbuf_append_str(&body, "chcp 65001 >nul\r\n");
    }
    for (const char *p = command; ok && *p; ++p) {
        if (*p == '\n') {
            ok = sc_strbuf_append_str(&body, "\r\n");
        } else if (*p != '\r') {
            ok = sc_strbuf_append_char(&body, *p);
        }
    }
    if (ok) {
        ok = sc_strbuf_append_str(&body, "\r\n");
    }
    if (!ok) {
        free(body.s);
        return false;
    }
    HANDLE f = CreateFileW(out_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_TEMPORARY, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        free(body.s);
        return false;
    }
    DWORD written = 0;
    size_t blen = strlen(body.s);
    ok = WriteFile(f, body.s, (DWORD) blen, &written, NULL) && written == blen;
    CloseHandle(f);
    free(body.s);
    if (!ok) {
        DeleteFileW(out_path);
    }
    return ok;
}

static bool
append_win32_arg(struct sc_strbuf *buf, const char *arg) {
    bool needs_quote = !*arg || strpbrk(arg, " \t\"") != NULL;
    if (!needs_quote) {
        return sc_strbuf_append_str(buf, arg);
    }
    if (!sc_strbuf_append_char(buf, '"')) {
        return false;
    }
    size_t bs = 0;
    for (const char *p = arg; *p; ++p) {
        if (*p == '\\') {
            ++bs;
        } else if (*p == '"') {
            for (size_t i = 0; i < bs * 2 + 1; ++i) {
                if (!sc_strbuf_append_char(buf, '\\')) {
                    return false;
                }
            }
            bs = 0;
            if (!sc_strbuf_append_char(buf, '"')) {
                return false;
            }
        } else {
            for (size_t i = 0; i < bs; ++i) {
                if (!sc_strbuf_append_char(buf, '\\')) {
                    return false;
                }
            }
            bs = 0;
            if (!sc_strbuf_append_char(buf, *p)) {
                return false;
            }
        }
    }
    for (size_t i = 0; i < bs * 2; ++i) {
        if (!sc_strbuf_append_char(buf, '\\')) {
            return false;
        }
    }
    return sc_strbuf_append_char(buf, '"');
}

static bool
run_process_captured(wchar_t *cmdline, wchar_t *env_block,
                     ULONGLONG deadline_tick, struct sc_adb_cmd_result *res) {
    HANDLE job_obj = NULL;
    HANDLE out_r = NULL, out_w = NULL, err_r = NULL, err_w = NULL;
    PROCESS_INFORMATION pi = {0};
    bool ok_ret = false;

    SECURITY_ATTRIBUTES sa = {
        .nLength = sizeof(sa),
        .lpSecurityDescriptor = NULL,
        .bInheritHandle = TRUE,
    };
    if (!CreatePipe(&out_r, &out_w, &sa, 0)
            || !CreatePipe(&err_r, &err_w, &sa, 0)) {
        snprintf(res->output, sizeof(res->output), "Failed to create pipes.");
        goto cleanup;
    }
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si = {
        .cb = sizeof(si),
        .dwFlags = STARTF_USESTDHANDLES,
        .hStdInput = INVALID_HANDLE_VALUE,
        .hStdOutput = out_w,
        .hStdError = err_w,
    };

    job_obj = CreateJobObjectW(NULL, NULL);
    if (job_obj) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli = {0};
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job_obj, JobObjectExtendedLimitInformation,
                                &jeli, sizeof(jeli));
    }

    DWORD flags = CREATE_NO_WINDOW | (env_block ? CREATE_UNICODE_ENVIRONMENT : 0);
    BOOL ok = CreateProcessW(NULL, cmdline, NULL, NULL, TRUE, flags,
                             env_block, NULL, &si, &pi);
    CloseHandle(out_w);
    out_w = NULL;
    CloseHandle(err_w);
    err_w = NULL;
    if (!ok) {
        snprintf(res->output, sizeof(res->output),
                 "Failed to launch command (%lu).", GetLastError());
        goto cleanup;
    }
    res->launched = true;
    if (job_obj) {
        AssignProcessToJobObject(job_obj, pi.hProcess);
    }

    char out_buf[1536] = {0};
    char err_buf[1024] = {0};
    struct pipe_reader r_out = {out_r, out_buf, sizeof(out_buf), 0};
    struct pipe_reader r_err = {err_r, err_buf, sizeof(err_buf), 0};
    HANDLE t_out = CreateThread(NULL, 0, pipe_reader_proc, &r_out, 0, NULL);
    HANDLE t_err = CreateThread(NULL, 0, pipe_reader_proc, &r_err, 0, NULL);

    bool finished = false;
    while (GetTickCount64() < deadline_tick) {
        if (atomic_load(&cmd_cancel)) {
            break;
        }
        if (WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0) {
            finished = true;
            break;
        }
    }
    if (!finished) {
        res->timed_out = !atomic_load(&cmd_cancel);
        if (job_obj) {
            TerminateJobObject(job_obj, 1);
        } else {
            TerminateProcess(pi.hProcess, 1);
        }
        WaitForSingleObject(pi.hProcess, 2000);
    }
    DWORD code = (DWORD) -1;
    GetExitCodeProcess(pi.hProcess, &code);
    res->exit_code = (int) code;

    if (t_out) {
        WaitForSingleObject(t_out, 2000);
        CloseHandle(t_out);
    }
    if (t_err) {
        WaitForSingleObject(t_err, 2000);
        CloseHandle(t_err);
    }

    trim_trailing_ws(out_buf, &r_out.len);
    trim_trailing_ws(err_buf, &r_err.len);
    append_output(res->output, sizeof(res->output), out_buf, NULL);
    append_output(res->output, sizeof(res->output), err_buf,
                  *out_buf ? " | " : NULL);
    ok_ret = true;

cleanup:
    if (pi.hThread) {
        CloseHandle(pi.hThread);
    }
    if (pi.hProcess) {
        CloseHandle(pi.hProcess);
    }
    if (job_obj) {
        CloseHandle(job_obj);
    }
    if (out_r) {
        CloseHandle(out_r);
    }
    if (out_w) {
        CloseHandle(out_w);
    }
    if (err_r) {
        CloseHandle(err_r);
    }
    if (err_w) {
        CloseHandle(err_w);
    }
    return ok_ret;
}

struct parsed_adb_line {
    char **argv;
    size_t argc;
};

static bool
try_run_direct_adb(const struct cmd_job *job, ULONGLONG deadline_tick,
                   struct sc_adb_cmd_result *res) {
    struct parsed_adb_line lines[32];
    size_t line_count = 0;

    const char *p = job->command;
    bool all_direct = true;
    while (*p) {
        const char *start = p;
        while (*p && *p != '\n' && *p != '\r') {
            ++p;
        }
        size_t len = (size_t) (p - start);
        while (*p == '\n' || *p == '\r') {
            ++p;
        }
        while (len > 0 && (*start == ' ' || *start == '\t')) {
            ++start;
            --len;
        }
        while (len > 0 && (start[len - 1] == ' ' || start[len - 1] == '\t')) {
            --len;
        }
        if (!len) {
            continue;
        }
        if (line_count >= ARRAY_LEN(lines)) {
            all_direct = false;
            break;
        }
        char *copy = malloc(len + 1);
        if (!copy) {
            all_direct = false;
            break;
        }
        memcpy(copy, start, len);
        copy[len] = '\0';
        bool ok = sc_adb_cmds_parse_direct_adb(copy, &lines[line_count].argv,
                                               &lines[line_count].argc);
        free(copy);
        if (!ok) {
            all_direct = false;
            break;
        }
        ++line_count;
    }

    if (!all_direct || line_count == 0) {
        for (size_t i = 0; i < line_count; ++i) {
            sc_adb_cmds_free_argv(lines[i].argv, lines[i].argc);
        }
        return false;
    }

    wchar_t exe_dir[MAX_PATH];
    get_exe_dir(exe_dir);
    wchar_t adb_path_w[MAX_PATH];
    if (*exe_dir) {
        swprintf(adb_path_w, MAX_PATH, L"%ls\\adb.exe", exe_dir);
        if (GetFileAttributesW(adb_path_w) == INVALID_FILE_ATTRIBUTES) {
            wcscpy(adb_path_w, L"adb.exe");
        }
    } else {
        wcscpy(adb_path_w, L"adb.exe");
    }
    char *adb_utf8 = sc_str_from_wchars(adb_path_w);

    res->exit_code = 0;
    for (size_t i = 0; i < line_count; ++i) {
        if (atomic_load(&cmd_cancel) || GetTickCount64() >= deadline_tick) {
            res->timed_out = !atomic_load(&cmd_cancel);
            break;
        }
        // Only inject -s <serial> if the user did not already pass -s.
        bool has_s = false;
        for (size_t j = 0; j < lines[i].argc; ++j) {
            if (strcmp(lines[i].argv[j], "-s") == 0) {
                has_s = true;
                break;
            }
        }
        struct sc_strbuf cmd_utf8;
        if (!sc_strbuf_init(&cmd_utf8, 128)) {
            res->exit_code = -1;
            break;
        }
        bool ok = append_win32_arg(&cmd_utf8, adb_utf8 ? adb_utf8 : "adb.exe");
        if (ok && *job->serial && !has_s) {
            ok = sc_strbuf_append_str(&cmd_utf8, " -s ")
              && append_win32_arg(&cmd_utf8, job->serial);
        }
        for (size_t j = 0; ok && j < lines[i].argc; ++j) {
            ok = sc_strbuf_append_char(&cmd_utf8, ' ')
              && append_win32_arg(&cmd_utf8, lines[i].argv[j]);
        }
        wchar_t *wcmd = ok ? sc_str_to_wchars(cmd_utf8.s) : NULL;
        free(cmd_utf8.s);
        if (!wcmd) {
            res->exit_code = -1;
            break;
        }
        run_process_captured(wcmd, NULL, deadline_tick, res);
        free(wcmd);
        if (res->timed_out || res->exit_code != 0) {
            break;
        }
    }

    free(adb_utf8);
    for (size_t i = 0; i < line_count; ++i) {
        sc_adb_cmds_free_argv(lines[i].argv, lines[i].argc);
    }
    return true;
}

static DWORD WINAPI
cmd_thread_proc(LPVOID arg) {
    struct cmd_job *job = arg;
    ULONGLONG start_tick = GetTickCount64();
    ULONGLONG deadline_tick = start_tick + SC_ADB_CMD_TIMEOUT_MS;

    struct sc_adb_cmd_result *res = calloc(1, sizeof(*res));
    if (!res) {
        free(job);
        return 1;
    }
    res->window_id = job->window_id;
    snprintf(res->name, sizeof(res->name), "%s", job->name);
    res->exit_code = -1;

    // Tier 1: Direct adb.exe (fastest; skips cmd.exe and temp file).
    if (try_run_direct_adb(job, deadline_tick, res)) {
        goto done;
    }

    wchar_t *env_block = sc_adb_cmds_environment(job->serial);
    bool is_single_line = strchr(job->command, '\n') == NULL;

    // Tier 2: Direct cmd.exe /d /c <command> for single-line shell commands.
    if (is_single_line && strlen(job->command) < 3800) {
        wchar_t *wcmd_body = sc_str_to_wchars(job->command);
        if (wcmd_body) {
            size_t cap = wcslen(wcmd_body) + 32;
            wchar_t *cmdline = malloc(cap * sizeof(*cmdline));
            if (cmdline) {
                swprintf(cmdline, cap, L"cmd.exe /d /c %ls", wcmd_body);
                run_process_captured(cmdline, env_block, deadline_tick, res);
                free(cmdline);
                free(wcmd_body);
                free(env_block);
                goto done;
            }
            free(wcmd_body);
        }
    }

    // Tier 3: Temporary .cmd script for multi-line general shell commands.
    wchar_t script_path[MAX_PATH] = {0};
    if (write_script_file(job->command, script_path)) {
        wchar_t cmdline[MAX_PATH + 64];
        swprintf(cmdline, ARRAY_LEN(cmdline), L"cmd.exe /d /c \"%ls\"",
                 script_path);
        run_process_captured(cmdline, env_block, deadline_tick, res);
        DeleteFileW(script_path);
    } else {
        snprintf(res->output, sizeof(res->output),
                 "Failed to create temporary command script.");
    }
    free(env_block);

done:
    res->duration_ms = (uint32_t) (GetTickCount64() - start_tick);
    free(job);
    if (!atomic_load(&cmd_cancel)) {
        if (!sc_push_event_with_data(SC_EVENT_ADB_CMD_FINISHED, res)) {
            free(res);
        }
    } else {
        free(res);
    }
    return 0;
}

static void
reap_finished_locked(void) {
    size_t write_idx = 0;
    for (size_t i = 0; i < active_count; ++i) {
        if (WaitForSingleObject(active_threads[i], 0) == WAIT_OBJECT_0) {
            CloseHandle(active_threads[i]);
        } else {
            active_threads[write_idx++] = active_threads[i];
        }
    }
    active_count = write_idx;
}

bool
sc_adb_cmds_run_async(uint32_t window_id, const char *serial, const char *name,
                      const char *command) {
    if (!name || !*name || !command || !*command) {
        return false;
    }
    struct cmd_job *job = calloc(1, sizeof(*job));
    if (!job) {
        return false;
    }
    job->window_id = window_id;
    if (serial && *serial) {
        snprintf(job->serial, sizeof(job->serial), "%s", serial);
    }
    snprintf(job->name, sizeof(job->name), "%s", name);
    snprintf(job->command, sizeof(job->command), "%s", command);

    AcquireSRWLockExclusive(&cmd_lock);
    reap_finished_locked();
    if (active_count >= SC_ADB_MAX_CONCURRENT) {
        ReleaseSRWLockExclusive(&cmd_lock);
        free(job);
        return false;
    }
    atomic_store(&cmd_cancel, false);
    HANDLE h = CreateThread(NULL, 0, cmd_thread_proc, job, 0, NULL);
    if (!h) {
        ReleaseSRWLockExclusive(&cmd_lock);
        free(job);
        return false;
    }
    active_threads[active_count++] = h;
    ReleaseSRWLockExclusive(&cmd_lock);
    return true;
}

void
sc_adb_cmds_shutdown(void) {
    atomic_store(&cmd_cancel, true);
    HANDLE local[SC_ADB_MAX_CONCURRENT];
    size_t count = 0;

    AcquireSRWLockExclusive(&cmd_lock);
    count = active_count;
    for (size_t i = 0; i < count; ++i) {
        local[i] = active_threads[i];
    }
    active_count = 0;
    ReleaseSRWLockExclusive(&cmd_lock);

    if (count > 0) {
        WaitForMultipleObjects((DWORD) count, local, TRUE, 5000);
        for (size_t i = 0; i < count; ++i) {
            CloseHandle(local[i]);
        }
    }
}

#endif // !SC_TEST
#endif // _WIN32
