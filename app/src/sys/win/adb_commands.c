#include "adb_commands.h"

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
#endif

#define SC_ADB_CMD_TIMEOUT_MS 30000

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
    // Skip leading blank whitespace/newlines.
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
    // Trim trailing blank whitespace/newlines while preserving internal newlines.
    while (n > 0 && (dst[n - 1] == ' ' || dst[n - 1] == '\t'
            || dst[n - 1] == '\n')) {
        --n;
    }
    dst[n] = '\0';
    return n > 0;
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
unescape_field(char *dst, size_t dst_size, const char *src, size_t src_len) {
    size_t i = 0, n = 0;
    while (i < src_len && n + 1 < dst_size) {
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

bool
sc_adb_cmds_add(struct sc_custom_adb_cmd_list *list, const char *name,
                const char *command) {
    if (!list || !name || !command) {
        return false;
    }
    struct sc_custom_adb_cmd item = {0};
    trim_name(item.name, sizeof(item.name), name);
    if (!*item.name || !normalize_command(item.command, sizeof(item.command),
                                          command)) {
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
    trim_name(item.name, sizeof(item.name), name);
    if (!*item.name || !normalize_command(item.command, sizeof(item.command),
                                          command)) {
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
        size_t raw_cmd_len = len - name_len - 1;
        char name[128];
        char cmd[4096];
        if (name_len >= sizeof(name)) {
            name_len = sizeof(name) - 1;
        }
        memcpy(name, line, name_len);
        name[name_len] = '\0';
        unescape_field(cmd, sizeof(cmd), tab + 1, raw_cmd_len);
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
        char cmd[4096];
        trim_name(name, sizeof(name), list->items[i].name);
        if (!*name || !normalize_command(cmd, sizeof(cmd),
                                         list->items[i].command)) {
            continue;
        }
        if (!sc_strbuf_append_str(&buf, name)
                || !sc_strbuf_append_char(&buf, '\t')
                || !append_escaped(&buf, cmd)
                || !sc_strbuf_append_char(&buf, '\n')) {
            free(buf.s);
            return NULL;
        }
    }
    return buf.s;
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

static wchar_t *
build_child_env(const char *serial) {
    wchar_t exe_dir[MAX_PATH] = {0};
    DWORD elen = GetModuleFileNameW(NULL, exe_dir, MAX_PATH);
    if (elen && elen < MAX_PATH) {
        wchar_t *slash = wcsrchr(exe_dir, L'\\');
        if (slash) {
            *slash = L'\0';
        }
    } else {
        exe_dir[0] = L'\0';
    }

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
                || env_key_matches(p, L"SCRCPY_SERIAL")) {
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
                || !wbuf_append(&out, &len, &cap, L"SCRCPY_SERIAL=", 14)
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
write_script_file(const char *command, wchar_t out_path[MAX_PATH]) {
    wchar_t temp_dir[MAX_PATH];
    DWORD tlen = GetTempPathW(MAX_PATH, temp_dir);
    if (!tlen || tlen >= MAX_PATH - 48) {
        return false;
    }
    int n = swprintf(out_path, MAX_PATH, L"%lsscrcpy-tray-cmd-%lu-%llu.cmd",
                     temp_dir, (unsigned long) GetCurrentProcessId(),
                     (unsigned long long) GetTickCount64());
    if (n <= 0 || n >= MAX_PATH) {
        return false;
    }
    struct sc_strbuf body;
    if (!sc_strbuf_init(&body, strlen(command) + 64)) {
        return false;
    }
    bool ok = sc_strbuf_append_str(&body, "@echo off\r\nchcp 65001 >nul\r\n");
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

    wchar_t script_path[MAX_PATH] = {0};
    bool script_created = false;
    wchar_t *env_block = NULL;
    HANDLE job_obj = NULL;
    HANDLE out_r = NULL, out_w = NULL, err_r = NULL, err_w = NULL;
    PROCESS_INFORMATION pi = {0};

    if (!write_script_file(job->command, script_path)) {
        snprintf(res->output, sizeof(res->output),
                 "Failed to create temporary command script.");
        goto done;
    }
    script_created = true;

    env_block = build_child_env(job->serial);

    SECURITY_ATTRIBUTES sa = {
        .nLength = sizeof(sa),
        .lpSecurityDescriptor = NULL,
        .bInheritHandle = TRUE,
    };
    if (!CreatePipe(&out_r, &out_w, &sa, 0)
            || !CreatePipe(&err_r, &err_w, &sa, 0)) {
        snprintf(res->output, sizeof(res->output), "Failed to create pipes.");
        goto done;
    }
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);

    wchar_t cmdline[MAX_PATH + 64];
    swprintf(cmdline, ARRAY_LEN(cmdline), L"cmd.exe /d /c \"%ls\"", script_path);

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

    DWORD flags = CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT;
    BOOL ok = CreateProcessW(NULL, cmdline, NULL, NULL, TRUE, flags,
                             env_block, NULL, &si, &pi);
    CloseHandle(out_w);
    out_w = NULL;
    CloseHandle(err_w);
    err_w = NULL;
    if (!ok) {
        snprintf(res->output, sizeof(res->output),
                 "Failed to launch shell command (%lu).", GetLastError());
        goto done;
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

    DWORD waited = 0;
    bool finished = false;
    while (waited < SC_ADB_CMD_TIMEOUT_MS) {
        if (atomic_load(&cmd_cancel)) {
            break;
        }
        if (WaitForSingleObject(pi.hProcess, 200) == WAIT_OBJECT_0) {
            finished = true;
            break;
        }
        waited += 200;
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
    if (script_created) {
        DeleteFileW(script_path);
    }
    free(env_block);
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
    if (!name || !*name || !command || !*command) {
        return false;
    }
    struct cmd_job *job = calloc(1, sizeof(*job));
    if (!job) {
        return false;
    }
    if (serial && *serial) {
        snprintf(job->serial, sizeof(job->serial), "%s", serial);
    }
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
