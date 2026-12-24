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
#  include "adb/adb.h"
#  include "events.h"
#  include "util/process.h"
# endif
# include "util/log.h"
# include "util/str.h"
# include "util/strbuf.h"
#endif

#define SC_ADB_CMD_TIMEOUT_MS 30000

static void
trim_and_sanitize(char *dst, size_t dst_size, const char *src) {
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

bool
sc_adb_cmds_add(struct sc_custom_adb_cmd_list *list, const char *name,
                const char *command) {
    if (!list || !name || !command) {
        return false;
    }
    struct sc_custom_adb_cmd item = {0};
    trim_and_sanitize(item.name, sizeof(item.name), name);
    trim_and_sanitize(item.command, sizeof(item.command), command);
    if (!*item.name || !*item.command) {
        return false;
    }
    if (list->count == list->cap) {
        size_t new_cap = list->cap ? list->cap * 2 : 8;
        struct sc_custom_adb_cmd *next =
            realloc(list->items, new_cap * sizeof(*next));
        if (!next) {
            return false;
        }
        list->items = next;
        list->cap = new_cap;
    }
    list->items[list->count++] = item;
    return true;
}

bool
sc_adb_cmds_update(struct sc_custom_adb_cmd_list *list, size_t index,
                   const char *name, const char *command) {
    if (!list || index >= list->count || !name || !command) {
        return false;
    }
    struct sc_custom_adb_cmd item = {0};
    trim_and_sanitize(item.name, sizeof(item.name), name);
    trim_and_sanitize(item.command, sizeof(item.command), command);
    if (!*item.name || !*item.command) {
        return false;
    }
    list->items[index] = item;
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
        const char *tab = memchr(line, '\t', len);
        if (!tab) {
            continue;
        }
        size_t name_len = (size_t) (tab - line);
        size_t cmd_len = len - name_len - 1;
        char name[128];
        char cmd[512];
        if (name_len >= sizeof(name)) {
            name_len = sizeof(name) - 1;
        }
        if (cmd_len >= sizeof(cmd)) {
            cmd_len = sizeof(cmd) - 1;
        }
        memcpy(name, line, name_len);
        name[name_len] = '\0';
        memcpy(cmd, tab + 1, cmd_len);
        cmd[cmd_len] = '\0';
        sc_adb_cmds_add(out, name, cmd);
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
        char name[128];
        char cmd[512];
        trim_and_sanitize(name, sizeof(name), list->items[i].name);
        trim_and_sanitize(cmd, sizeof(cmd), list->items[i].command);
        if (!*name || !*cmd) {
            continue;
        }
        if (!sc_strbuf_append_str(&buf, name)
                || !sc_strbuf_append_char(&buf, '\t')
                || !sc_strbuf_append_str(&buf, cmd)
                || !sc_strbuf_append_char(&buf, '\n')) {
            free(buf.s);
            return NULL;
        }
    }
    return buf.s;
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
sc_adb_cmds_tokenize_args(const char *command, char ***out_argv,
                          size_t *out_argc) {
    if (!command || !out_argv || !out_argc) {
        return false;
    }
    *out_argv = NULL;
    *out_argc = 0;

    char **argv = NULL;
    size_t argc = 0;
    size_t cap = 0;
    const char *p = command;

    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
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
            if (!quote && (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n')) {
                break;
            }
            if (quote) {
                if (ch == quote) {
                    quote = 0;
                    ++p;
                    continue;
                }
                if (ch == '\\' && quote == '"' && (p[1] == '"' || p[1] == '\\')) {
                    ++p;
                    ch = *p;
                }
            } else if (ch == '"' || ch == '\'') {
                quote = ch;
                ++p;
                continue;
            } else if (ch == '\\' && (p[1] == '"' || p[1] == '\'' || p[1] == '\\')) {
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

    if (argc > 0 && (str_ieq(argv[0], "adb") || str_ieq(argv[0], "adb.exe"))) {
        free(argv[0]);
        if (argc > 1) {
            memmove(&argv[0], &argv[1], (argc - 1) * sizeof(*argv));
        }
        --argc;
    }
    if (argc == 0) {
        goto fail;
    }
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
    int dn = swprintf(dir_out, MAX_PATH, L"%ls\\scrcpy-tray", base);
    int fn = swprintf(file_out, MAX_PATH, L"%ls\\scrcpy-tray\\commands.tsv", base);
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
        return true; // No saved commands yet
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
    char serial[128];
    char name[128];
    char command[512];
};

struct pipe_reader {
    HANDLE pipe;
    char *buf;
    size_t cap;
    size_t len;
};

static SRWLOCK cmd_lock = SRWLOCK_INIT;
static HANDLE cmd_thread = NULL;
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

static DWORD WINAPI
cmd_thread_proc(LPVOID arg) {
    struct cmd_job *job = arg;
    struct sc_adb_cmd_result *res = calloc(1, sizeof(*res));
    if (!res) {
        free(job);
        return 1;
    }
    snprintf(res->name, sizeof(res->name), "%s", job->name);
    res->exit_code = -1;

    char **tokens = NULL;
    size_t tok_count = 0;
    if (!sc_adb_cmds_tokenize_args(job->command, &tokens, &tok_count)) {
        snprintf(res->output, sizeof(res->output), "Invalid command syntax.");
        goto done;
    }

    const char *adb = sc_adb_get_executable();
    if (!adb) {
        snprintf(res->output, sizeof(res->output), "adb executable not found.");
        goto done;
    }

    char **argv = malloc((tok_count + 4) * sizeof(*argv));
    if (!argv) {
        snprintf(res->output, sizeof(res->output), "Out of memory.");
        goto done;
    }
    argv[0] = (char *) adb;
    argv[1] = "-s";
    argv[2] = job->serial;
    for (size_t i = 0; i < tok_count; ++i) {
        argv[3 + i] = tokens[i];
    }
    argv[3 + tok_count] = NULL;

    sc_pid pid = SC_PROCESS_NONE;
    sc_pipe pout = NULL, perr = NULL;
    enum sc_process_result pr =
        sc_process_execute_p((const char *const *) argv, &pid, 0,
                             NULL, &pout, &perr);
    free(argv);
    if (pr != SC_PROCESS_SUCCESS) {
        snprintf(res->output, sizeof(res->output),
                 "Failed to launch adb command.");
        goto done;
    }
    res->launched = true;

    char out_buf[1536] = {0};
    char err_buf[1024] = {0};
    struct pipe_reader r_out = {pout, out_buf, sizeof(out_buf), 0};
    struct pipe_reader r_err = {perr, err_buf, sizeof(err_buf), 0};
    HANDLE t_out = CreateThread(NULL, 0, pipe_reader_proc, &r_out, 0, NULL);
    HANDLE t_err = CreateThread(NULL, 0, pipe_reader_proc, &r_err, 0, NULL);

    DWORD waited = 0;
    bool finished = false;
    while (waited < SC_ADB_CMD_TIMEOUT_MS) {
        if (atomic_load(&cmd_cancel)) {
            break;
        }
        DWORD step = WaitForSingleObject(pid, 200);
        if (step == WAIT_OBJECT_0) {
            finished = true;
            break;
        }
        waited += 200;
    }
    if (!finished) {
        res->timed_out = !atomic_load(&cmd_cancel);
        sc_process_terminate(pid);
        WaitForSingleObject(pid, 2000);
    }
    DWORD code = (DWORD) -1;
    GetExitCodeProcess(pid, &code);
    res->exit_code = (int) code;
    sc_process_close(pid);

    if (t_out) {
        WaitForSingleObject(t_out, 2000);
        CloseHandle(t_out);
    }
    if (t_err) {
        WaitForSingleObject(t_err, 2000);
        CloseHandle(t_err);
    }
    sc_pipe_close(pout);
    sc_pipe_close(perr);

    // Trim trailing CR/LF/spaces for cleaner display
    while (r_out.len > 0 && (out_buf[r_out.len - 1] == '\r'
            || out_buf[r_out.len - 1] == '\n' || out_buf[r_out.len - 1] == ' ')) {
        out_buf[--r_out.len] = '\0';
    }
    while (r_err.len > 0 && (err_buf[r_err.len - 1] == '\r'
            || err_buf[r_err.len - 1] == '\n' || err_buf[r_err.len - 1] == ' ')) {
        err_buf[--r_err.len] = '\0';
    }
    append_output(res->output, sizeof(res->output), out_buf, NULL);
    append_output(res->output, sizeof(res->output), err_buf,
                  *out_buf ? "[stderr]\n" : NULL);

done:
    sc_adb_cmds_free_argv(tokens, tok_count);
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

bool
sc_adb_cmds_run_async(const char *serial, const char *name,
                      const char *command) {
    if (!serial || !*serial || !name || !*name || !command || !*command) {
        return false;
    }
    struct cmd_job *job = calloc(1, sizeof(*job));
    if (!job) {
        return false;
    }
    snprintf(job->serial, sizeof(job->serial), "%s", serial);
    snprintf(job->name, sizeof(job->name), "%s", name);
    snprintf(job->command, sizeof(job->command), "%s", command);

    AcquireSRWLockExclusive(&cmd_lock);
    if (cmd_thread) {
        if (WaitForSingleObject(cmd_thread, 0) == WAIT_OBJECT_0) {
            CloseHandle(cmd_thread);
            cmd_thread = NULL;
        } else {
            ReleaseSRWLockExclusive(&cmd_lock);
            free(job);
            return false;
        }
    }
    atomic_store(&cmd_cancel, false);
    HANDLE h = CreateThread(NULL, 0, cmd_thread_proc, job, 0, NULL);
    if (!h) {
        ReleaseSRWLockExclusive(&cmd_lock);
        free(job);
        return false;
    }
    cmd_thread = h;
    ReleaseSRWLockExclusive(&cmd_lock);
    return true;
}

void
sc_adb_cmds_shutdown(void) {
    atomic_store(&cmd_cancel, true);
    AcquireSRWLockExclusive(&cmd_lock);
    HANDLE h = cmd_thread;
    cmd_thread = NULL;
    ReleaseSRWLockExclusive(&cmd_lock);
    if (h) {
        WaitForSingleObject(h, 5000);
        CloseHandle(h);
    }
}

#endif // !SC_TEST
#endif // _WIN32
