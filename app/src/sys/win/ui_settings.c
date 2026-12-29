#include "ui_settings.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
# include <windows.h>
#endif

#include "util/strbuf.h"

#define SC_UI_MIN_DIM 200
#define SC_UI_MAX_DIM 16384

static bool
parse_int_strict(const char *s, int *out) {
    if (!s || !*s) {
        return false;
    }
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end == s || *end != '\0' || v < 0 || v > 1000000L) {
        return false;
    }
    *out = (int) v;
    return true;
}

bool
sc_ui_settings_parse(const char *text, struct sc_ui_settings *out) {
    if (!out) {
        return false;
    }
    *out = (struct sc_ui_settings) {0};
    if (!text || !*text) {
        return true;
    }
    int w = 0, h = 0;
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
        if (!len || line[0] == '#' || line[0] == ';') {
            continue;
        }
        const char *eq = memchr(line, '=', len);
        if (!eq) {
            continue;
        }
        size_t klen = (size_t) (eq - line);
        size_t vlen = len - klen - 1;
        char key[64], val[64];
        if (klen >= sizeof(key) || vlen >= sizeof(val)) {
            continue;
        }
        memcpy(key, line, klen);
        key[klen] = '\0';
        memcpy(val, eq + 1, vlen);
        val[vlen] = '\0';

        int parsed = 0;
        if (strcmp(key, "window_w") == 0) {
            if (parse_int_strict(val, &parsed)) {
                w = parsed;
            }
        } else if (strcmp(key, "window_h") == 0) {
            if (parse_int_strict(val, &parsed)) {
                h = parsed;
            }
        } else if (strcmp(key, "terminal_collapsed") == 0) {
            out->terminal_collapsed = !strcmp(val, "1");
        } else if (strcmp(key, "panel_width_dip") == 0) {
            if (parse_int_strict(val, &parsed) && parsed <= SC_UI_MAX_DIM) {
                out->panel_width_dip = parsed;
            }
        } else if (strcmp(key, "terminal_height_dip") == 0) {
            if (parse_int_strict(val, &parsed) && parsed <= SC_UI_MAX_DIM) {
                out->terminal_height_dip = parsed;
            }
        } else if (strcmp(key, "panel_expanded") == 0) {
            if (strcmp(val, "1") == 0) {
                out->panel_expanded = true;
            } else if (strcmp(val, "0") == 0) {
                out->panel_expanded = false;
            }
        }
    }
    if (w >= SC_UI_MIN_DIM && w <= SC_UI_MAX_DIM
            && h >= SC_UI_MIN_DIM && h <= SC_UI_MAX_DIM) {
        out->window_w = w;
        out->window_h = h;
        out->has_window_size = true;
    }
    return true;
}

char *
sc_ui_settings_serialize(const struct sc_ui_settings *s) {
    if (!s) {
        return NULL;
    }
    struct sc_strbuf buf;
    if (!sc_strbuf_init(&buf, 128)) {
        return NULL;
    }
    char line[128];
    if (s->has_window_size && s->window_w >= SC_UI_MIN_DIM
            && s->window_h >= SC_UI_MIN_DIM) {
        snprintf(line, sizeof(line), "window_w=%d\nwindow_h=%d\n",
                 s->window_w, s->window_h);
        if (!sc_strbuf_append_str(&buf, line)) {
            free(buf.s);
            return NULL;
        }
    }
    snprintf(line, sizeof(line), "panel_expanded=%d\nterminal_collapsed=%d\n"
             "panel_width_dip=%d\nterminal_height_dip=%d\n",
             s->panel_expanded, s->terminal_collapsed,
             s->panel_width_dip, s->terminal_height_dip);
    if (!sc_strbuf_append_str(&buf, line)) {
        free(buf.s);
        return NULL;
    }
    return buf.s;
}

#ifdef _WIN32

static bool
get_settings_paths(wchar_t dir_out[MAX_PATH], wchar_t file_out[MAX_PATH]) {
    wchar_t base[MAX_PATH];
    DWORD len = GetEnvironmentVariableW(L"APPDATA", base, MAX_PATH);
    if (!len || len >= MAX_PATH - 48) {
        return false;
    }
    int dn = swprintf(dir_out, MAX_PATH, L"%ls\\jj-scrcpy", base);
    int fn = swprintf(file_out, MAX_PATH, L"%ls\\jj-scrcpy\\settings.ini", base);
    return dn > 0 && dn < MAX_PATH && fn > 0 && fn < MAX_PATH;
}

bool
sc_ui_settings_load(struct sc_ui_settings *out) {
    if (!out) {
        return false;
    }
    *out = (struct sc_ui_settings) {0};
    wchar_t dir[MAX_PATH], file_path[MAX_PATH];
    if (!get_settings_paths(dir, file_path)) {
        return false;
    }
    HANDLE f = CreateFileW(file_path, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        return true;
    }
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(f, &sz) || sz.QuadPart < 0 || sz.QuadPart > 64 * 1024) {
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
    bool ok = sc_ui_settings_parse(buf, out);
    free(buf);
    return ok;
}

bool
sc_ui_settings_save(const struct sc_ui_settings *s) {
    if (!s) {
        return false;
    }
    wchar_t dir[MAX_PATH], file_path[MAX_PATH], tmp_path[MAX_PATH];
    if (!get_settings_paths(dir, file_path)) {
        return false;
    }
    int tn = swprintf(tmp_path, MAX_PATH, L"%ls.tmp", file_path);
    if (tn <= 0 || tn >= MAX_PATH) {
        return false;
    }
    CreateDirectoryW(dir, NULL);
    char *data = sc_ui_settings_serialize(s);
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
    bool ok = WriteFile(f, data, (DWORD) len, &written, NULL) && written == len;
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

#endif // _WIN32
