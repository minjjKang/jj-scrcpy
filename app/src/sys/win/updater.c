#include "updater.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
# include <windows.h>
# include <winhttp.h>
# include <bcrypt.h>
# include <stdatomic.h>
# ifndef SC_TEST
#  include "events.h"
# endif
# include "util/log.h"
# include "util/str.h"
#endif

#define SC_UPDATER_MAX_API_BYTES       (512u * 1024u)
#define SC_UPDATER_MAX_SUMS_BYTES      (64u * 1024u)
#define SC_UPDATER_MAX_INSTALLER_BYTES (128u * 1024u * 1024u)
#define SC_UPDATER_MAX_REDIRECTS       5
#define SC_UPDATER_MAX_URL_LEN         8192u

#ifndef SCRCPY_TRAY_VERSION
# define SCRCPY_TRAY_VERSION "1.0.0"
#endif
#ifndef SCRCPY_TRAY_GITHUB_REPO
# define SCRCPY_TRAY_GITHUB_REPO "minjjKang/scrcpy-tray"
#endif

static bool
is_hex_digit(char c) {
    return (c >= '0' && c <= '9')
        || (c >= 'a' && c <= 'f')
        || (c >= 'A' && c <= 'F');
}

static bool
copy_bounded(char *dst, size_t dst_size, const char *src, size_t src_len) {
    if (!dst || !dst_size || src_len >= dst_size) {
        return false;
    }
    if (src_len) {
        memcpy(dst, src, src_len);
    }
    dst[src_len] = '\0';
    return true;
}

static bool
str_ieq_n(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        if (tolower((unsigned char) a[i]) != tolower((unsigned char) b[i])) {
            return false;
        }
    }
    return true;
}

static bool
starts_with(const char *s, const char *prefix) {
    size_t plen = strlen(prefix);
    return strncmp(s, prefix, plen) == 0;
}

static bool
ends_with(const char *s, const char *suffix) {
    size_t slen = strlen(s);
    size_t xlen = strlen(suffix);
    return slen >= xlen && strcmp(s + slen - xlen, suffix) == 0;
}

static bool
parse_u32_part(const char **p, uint32_t *out) {
    const char *s = *p;
    if (!isdigit((unsigned char) *s)) {
        return false;
    }
    uint64_t val = 0;
    while (isdigit((unsigned char) *s)) {
        val = val * 10u + (uint64_t) (*s - '0');
        if (val > UINT32_MAX) {
            return false;
        }
        ++s;
    }
    *out = (uint32_t) val;
    *p = s;
    return true;
}

bool
sc_semver_parse(const char *s, struct sc_semver *out) {
    if (!s || !out) {
        return false;
    }
    if (*s == 'v' || *s == 'V') {
        ++s;
    }
    struct sc_semver v = {0};
    if (!parse_u32_part(&s, &v.major) || *s++ != '.') {
        return false;
    }
    if (!parse_u32_part(&s, &v.minor) || *s++ != '.') {
        return false;
    }
    if (!parse_u32_part(&s, &v.patch)) {
        return false;
    }
    if (*s == '-') {
        v.prerelease = true;
        ++s;
        if (!*s) {
            return false;
        }
        while (*s && *s != '+') {
            if (!isalnum((unsigned char) *s) && *s != '.' && *s != '-') {
                return false;
            }
            ++s;
        }
    }
    if (*s == '+') {
        ++s;
        if (!*s) {
            return false;
        }
        while (*s) {
            if (!isalnum((unsigned char) *s) && *s != '.' && *s != '-') {
                return false;
            }
            ++s;
        }
    }
    if (*s != '\0') {
        return false;
    }
    *out = v;
    return true;
}

int
sc_semver_compare(const struct sc_semver *a, const struct sc_semver *b) {
    if (a->major != b->major) {
        return a->major < b->major ? -1 : 1;
    }
    if (a->minor != b->minor) {
        return a->minor < b->minor ? -1 : 1;
    }
    if (a->patch != b->patch) {
        return a->patch < b->patch ? -1 : 1;
    }
    if (a->prerelease != b->prerelease) {
        return a->prerelease ? -1 : 1;
    }
    return 0;
}

bool
sc_updater_url_allowed(const char *url) {
    if (!url || strncmp(url, "https://", 8) != 0) {
        return false;
    }
    const char *host = url + 8;
    const char *end = host;
    while (*end && *end != '/' && *end != '?' && *end != '#') {
        if (*end == '@' || isspace((unsigned char) *end)) {
            return false;
        }
        ++end;
    }
    size_t host_len = (size_t) (end - host);
    if (!host_len) {
        return false;
    }
    const char *colon = memchr(host, ':', host_len);
    if (colon) {
        const char *port = colon + 1;
        size_t port_len = (size_t) (end - port);
        if (port_len != 3 || memcmp(port, "443", 3) != 0) {
            return false;
        }
        host_len = (size_t) (colon - host);
    }
    static const char *const allowed[] = {
        "api.github.com",
        "github.com",
        "objects.githubusercontent.com",
        "release-assets.githubusercontent.com",
        "github-releases.githubusercontent.com",
    };
    for (size_t i = 0; i < ARRAY_LEN(allowed); ++i) {
        size_t alen = strlen(allowed[i]);
        if (host_len == alen && str_ieq_n(host, allowed[i], alen)) {
            return true;
        }
    }
    return false;
}

bool
sc_updater_parse_sha256sums(const char *text, const char *filename,
                            char out_hex[65]) {
    if (!text || !filename || !*filename || !out_hex) {
        return false;
    }
    size_t target_len = strlen(filename);
    const char *p = text;
    while (*p) {
        const char *line = p;
        while (*p && *p != '\n' && *p != '\r') {
            ++p;
        }
        size_t line_len = (size_t) (p - line);
        while (*p == '\n' || *p == '\r') {
            ++p;
        }
        if (line_len < 66) {
            continue;
        }
        bool hex_ok = true;
        for (size_t i = 0; i < 64; ++i) {
            if (!is_hex_digit(line[i])) {
                hex_ok = false;
                break;
            }
        }
        if (!hex_ok || (line[64] != ' ' && line[64] != '\t')) {
            continue;
        }
        size_t pos = 64;
        while (pos < line_len && (line[pos] == ' ' || line[pos] == '\t')) {
            ++pos;
        }
        if (pos < line_len && line[pos] == '*') {
            ++pos;
        }
        if (line_len - pos == target_len
                && memcmp(line + pos, filename, target_len) == 0) {
            for (size_t i = 0; i < 64; ++i) {
                out_hex[i] = (char) tolower((unsigned char) line[i]);
            }
            out_hex[64] = '\0';
            return true;
        }
    }
    return false;
}

/* --- Minimal strict JSON scanner for GitHub releases/latest payload --- */

struct json_cursor {
    const char *s;
    size_t len;
    size_t pos;
};

static void
json_skip_ws(struct json_cursor *c) {
    while (c->pos < c->len) {
        char ch = c->s[c->pos];
        if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') {
            ++c->pos;
        } else {
            break;
        }
    }
}

static bool
append_utf8_codepoint(char *out, size_t out_size, size_t *out_len, uint32_t cp) {
    if (cp <= 0x7Fu) {
        if (*out_len + 1 >= out_size) {
            return false;
        }
        out[(*out_len)++] = (char) cp;
    } else if (cp <= 0x7FFu) {
        if (*out_len + 2 >= out_size) {
            return false;
        }
        out[(*out_len)++] = (char) (0xC0u | (cp >> 6));
        out[(*out_len)++] = (char) (0x80u | (cp & 0x3Fu));
    } else {
        if (*out_len + 3 >= out_size) {
            return false;
        }
        out[(*out_len)++] = (char) (0xE0u | (cp >> 12));
        out[(*out_len)++] = (char) (0x80u | ((cp >> 6) & 0x3Fu));
        out[(*out_len)++] = (char) (0x80u | (cp & 0x3Fu));
    }
    return true;
}

static bool
json_read_hex4(struct json_cursor *c, uint32_t *out) {
    if (c->pos + 4 > c->len) {
        return false;
    }
    uint32_t val = 0;
    for (int i = 0; i < 4; ++i) {
        char ch = c->s[c->pos++];
        val <<= 4;
        if (ch >= '0' && ch <= '9') {
            val |= (uint32_t) (ch - '0');
        } else if (ch >= 'a' && ch <= 'f') {
            val |= (uint32_t) (ch - 'a' + 10);
        } else if (ch >= 'A' && ch <= 'F') {
            val |= (uint32_t) (ch - 'A' + 10);
        } else {
            return false;
        }
    }
    *out = val;
    return true;
}

static bool
json_read_string(struct json_cursor *c, char *out, size_t out_size,
                 bool *truncated) {
    json_skip_ws(c);
    if (c->pos >= c->len || c->s[c->pos] != '"') {
        return false;
    }
    ++c->pos;
    size_t n = 0;
    bool trunc = false;
    while (c->pos < c->len) {
        char ch = c->s[c->pos++];
        if (ch == '"') {
            if (out && out_size) {
                out[n] = '\0';
            }
            if (truncated) {
                *truncated = trunc;
            }
            return true;
        }
        if ((unsigned char) ch < 0x20u) {
            return false;
        }
        if (ch == '\\') {
            if (c->pos >= c->len) {
                return false;
            }
            char esc = c->s[c->pos++];
            if (esc == 'u') {
                uint32_t cp = 0;
                if (!json_read_hex4(c, &cp)) {
                    return false;
                }
                if (out && out_size && !trunc) {
                    if (!append_utf8_codepoint(out, out_size, &n, cp)) {
                        trunc = true;
                    }
                }
                continue;
            }
            switch (esc) {
                case '"':  ch = '"';  break;
                case '\\': ch = '\\'; break;
                case '/':  ch = '/';  break;
                case 'b':  ch = '\b'; break;
                case 'f':  ch = '\f'; break;
                case 'n':  ch = '\n'; break;
                case 'r':  ch = '\r'; break;
                case 't':  ch = '\t'; break;
                default: return false;
            }
        }
        if (out && out_size && !trunc) {
            if (n + 1 < out_size) {
                out[n++] = ch;
            } else {
                trunc = true;
            }
        }
    }
    return false;
}

static bool
json_skip_value(struct json_cursor *c) {
    json_skip_ws(c);
    if (c->pos >= c->len) {
        return false;
    }
    char ch = c->s[c->pos];
    if (ch == '"') {
        return json_read_string(c, NULL, 0, NULL);
    }
    if (ch == '{' || ch == '[') {
        int depth = 1;
        ++c->pos;
        while (c->pos < c->len && depth > 0) {
            char d = c->s[c->pos];
            if (d == '"') {
                if (!json_read_string(c, NULL, 0, NULL)) {
                    return false;
                }
                continue;
            }
            if (d == '{' || d == '[') {
                ++depth;
            } else if (d == '}' || d == ']') {
                --depth;
            }
            ++c->pos;
        }
        return depth == 0;
    }
    while (c->pos < c->len) {
        char d = c->s[c->pos];
        if (d == ',' || d == '}' || d == ']'
                || d == ' ' || d == '\t' || d == '\n' || d == '\r') {
            break;
        }
        ++c->pos;
    }
    return true;
}

static bool
json_read_bool(struct json_cursor *c, bool *out) {
    json_skip_ws(c);
    if (c->pos + 4 <= c->len && memcmp(c->s + c->pos, "true", 4) == 0) {
        c->pos += 4;
        *out = true;
        return true;
    }
    if (c->pos + 5 <= c->len && memcmp(c->s + c->pos, "false", 5) == 0) {
        c->pos += 5;
        *out = false;
        return true;
    }
    return false;
}

static bool
parse_digest_sha256(const char *digest, char out_hex[65]) {
    if (strncmp(digest, "sha256:", 7) != 0) {
        return false;
    }
    const char *hex = digest + 7;
    if (strlen(hex) != 64) {
        return false;
    }
    for (size_t i = 0; i < 64; ++i) {
        if (!is_hex_digit(hex[i])) {
            return false;
        }
        out_hex[i] = (char) tolower((unsigned char) hex[i]);
    }
    out_hex[64] = '\0';
    return true;
}

static bool
parse_asset_object(struct json_cursor *c, struct sc_update_info *out) {
    json_skip_ws(c);
    if (c->pos >= c->len || c->s[c->pos] != '{') {
        return false;
    }
    ++c->pos;
    char name[128] = {0};
    char url[512] = {0};
    char digest[96] = {0};
    bool name_trunc = false;
    bool url_trunc = false;
    bool digest_trunc = false;

    json_skip_ws(c);
    if (c->pos < c->len && c->s[c->pos] == '}') {
        ++c->pos;
        return true;
    }
    while (c->pos < c->len) {
        char key[64];
        bool key_trunc = false;
        if (!json_read_string(c, key, sizeof(key), &key_trunc)) {
            return false;
        }
        json_skip_ws(c);
        if (c->pos >= c->len || c->s[c->pos] != ':') {
            return false;
        }
        ++c->pos;
        if (!key_trunc && strcmp(key, "name") == 0) {
            if (!json_read_string(c, name, sizeof(name), &name_trunc)) {
                return false;
            }
        } else if (!key_trunc && strcmp(key, "browser_download_url") == 0) {
            if (!json_read_string(c, url, sizeof(url), &url_trunc)) {
                return false;
            }
        } else if (!key_trunc && strcmp(key, "digest") == 0) {
            json_skip_ws(c);
            if (c->pos < c->len && c->s[c->pos] == '"') {
                if (!json_read_string(c, digest, sizeof(digest), &digest_trunc)) {
                    return false;
                }
            } else if (!json_skip_value(c)) {
                return false;
            }
        } else {
            if (!json_skip_value(c)) {
                return false;
            }
        }
        json_skip_ws(c);
        if (c->pos >= c->len) {
            return false;
        }
        if (c->s[c->pos] == ',') {
            ++c->pos;
            continue;
        }
        if (c->s[c->pos] == '}') {
            ++c->pos;
            break;
        }
        return false;
    }

    if (!name_trunc && !url_trunc && *name && *url) {
        if (starts_with(name, "scrcpy-tray-Setup-")
                && ends_with(name, "-win64.exe")
                && !*out->installer_url) {
            copy_bounded(out->installer_name, sizeof(out->installer_name),
                         name, strlen(name));
            copy_bounded(out->installer_url, sizeof(out->installer_url),
                         url, strlen(url));
            if (!digest_trunc && *digest) {
                parse_digest_sha256(digest, out->expected_sha256);
            }
        } else if (strcmp(name, "SHA256SUMS.txt") == 0
                && !*out->checksums_url) {
            copy_bounded(out->checksums_url, sizeof(out->checksums_url),
                         url, strlen(url));
        }
    }
    return true;
}

bool
sc_updater_parse_release_json(const char *json, size_t len,
                              struct sc_update_info *out) {
    if (!json || !len || !out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    struct json_cursor c = {.s = json, .len = len, .pos = 0};
    json_skip_ws(&c);
    if (c.pos >= c.len || c.s[c.pos] != '{') {
        return false;
    }
    ++c.pos;

    bool draft = false;
    bool prerelease = false;
    bool tag_trunc = false;
    bool html_trunc = false;

    json_skip_ws(&c);
    if (c.pos < c.len && c.s[c.pos] == '}') {
        return false;
    }
    while (c.pos < c.len) {
        char key[64];
        bool key_trunc = false;
        if (!json_read_string(&c, key, sizeof(key), &key_trunc)) {
            return false;
        }
        json_skip_ws(&c);
        if (c.pos >= c.len || c.s[c.pos] != ':') {
            return false;
        }
        ++c.pos;
        if (!key_trunc && strcmp(key, "tag_name") == 0) {
            if (!json_read_string(&c, out->tag, sizeof(out->tag), &tag_trunc)) {
                return false;
            }
        } else if (!key_trunc && strcmp(key, "html_url") == 0) {
            if (!json_read_string(&c, out->html_url, sizeof(out->html_url),
                                  &html_trunc)) {
                return false;
            }
        } else if (!key_trunc && strcmp(key, "draft") == 0) {
            if (!json_read_bool(&c, &draft)) {
                return false;
            }
        } else if (!key_trunc && strcmp(key, "prerelease") == 0) {
            if (!json_read_bool(&c, &prerelease)) {
                return false;
            }
        } else if (!key_trunc && strcmp(key, "assets") == 0) {
            json_skip_ws(&c);
            if (c.pos >= c.len || c.s[c.pos] != '[') {
                return false;
            }
            ++c.pos;
            json_skip_ws(&c);
            if (c.pos < c.len && c.s[c.pos] == ']') {
                ++c.pos;
            } else {
                while (c.pos < c.len) {
                    if (!parse_asset_object(&c, out)) {
                        return false;
                    }
                    json_skip_ws(&c);
                    if (c.pos >= c.len) {
                        return false;
                    }
                    if (c.s[c.pos] == ',') {
                        ++c.pos;
                        continue;
                    }
                    if (c.s[c.pos] == ']') {
                        ++c.pos;
                        break;
                    }
                    return false;
                }
            }
        } else {
            if (!json_skip_value(&c)) {
                return false;
            }
        }
        json_skip_ws(&c);
        if (c.pos >= c.len) {
            return false;
        }
        if (c.s[c.pos] == ',') {
            ++c.pos;
            continue;
        }
        if (c.s[c.pos] == '}') {
            ++c.pos;
            break;
        }
        return false;
    }

    (void) html_trunc;
    if (draft || prerelease || tag_trunc || !*out->tag
            || !*out->installer_name || !*out->installer_url) {
        return false;
    }
    struct sc_semver sv;
    if (!sc_semver_parse(out->tag, &sv)) {
        return false;
    }
    const char *ver = (out->tag[0] == 'v' || out->tag[0] == 'V')
                    ? out->tag + 1 : out->tag;
    if (!copy_bounded(out->version, sizeof(out->version), ver, strlen(ver))) {
        return false;
    }
    return true;
}

#ifdef _WIN32

static void
bytes_to_hex(const unsigned char *bytes, size_t len, char *out) {
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < len; ++i) {
        out[i * 2] = hex[(bytes[i] >> 4) & 0x0Fu];
        out[i * 2 + 1] = hex[bytes[i] & 0x0Fu];
    }
    out[len * 2] = '\0';
}

bool
sc_updater_sha256_file(const wchar_t *path, char out_hex[65]) {
    if (!path || !out_hex) {
        return false;
    }
    bool ok = false;
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE hash = NULL;
    unsigned char *obj = NULL;
    HANDLE file = INVALID_HANDLE_VALUE;
    unsigned char *buf = NULL;

    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(
            &alg, BCRYPT_SHA256_ALGORITHM, NULL, 0))) {
        goto end;
    }
    DWORD obj_len = 0, cb = 0;
    if (!BCRYPT_SUCCESS(BCryptGetProperty(
            alg, BCRYPT_OBJECT_LENGTH, (PUCHAR) &obj_len, sizeof(obj_len),
            &cb, 0))) {
        goto end;
    }
    obj = malloc(obj_len);
    buf = malloc(65536);
    if (!obj || !buf) {
        goto end;
    }
    if (!BCRYPT_SUCCESS(BCryptCreateHash(
            alg, &hash, obj, obj_len, NULL, 0, 0))) {
        goto end;
    }
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                       OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        goto end;
    }
    for (;;) {
        DWORD read = 0;
        if (!ReadFile(file, buf, 65536, &read, NULL)) {
            goto end;
        }
        if (!read) {
            break;
        }
        if (!BCRYPT_SUCCESS(BCryptHashData(hash, buf, read, 0))) {
            goto end;
        }
    }
    unsigned char digest[32];
    if (!BCRYPT_SUCCESS(BCryptFinishHash(hash, digest, sizeof(digest), 0))) {
        goto end;
    }
    bytes_to_hex(digest, sizeof(digest), out_hex);
    ok = true;

end:
    if (file != INVALID_HANDLE_VALUE) {
        CloseHandle(file);
    }
    if (hash) {
        BCryptDestroyHash(hash);
    }
    free(buf);
    free(obj);
    if (alg) {
        BCryptCloseAlgorithmProvider(alg, 0);
    }
    return ok;
}

#ifndef SC_TEST

static SRWLOCK updater_lock = SRWLOCK_INIT;
static HANDLE updater_thread = NULL;
static atomic_bool updater_busy = false;
static atomic_bool updater_cancel = false;

static void
set_err(char *dst, size_t size, const char *msg) {
    if (!dst || !size) {
        return;
    }
    snprintf(dst, size, "%s", msg ? msg : "Unknown error");
}

static void
track_thread_done(void) {
    atomic_store(&updater_busy, false);
}

static void
cleanup_finished_thread_locked(void) {
    if (updater_thread) {
        DWORD timeout = atomic_load(&updater_busy) ? 0 : 2000;
        DWORD state = WaitForSingleObject(updater_thread, timeout);
        if (state == WAIT_OBJECT_0) {
            CloseHandle(updater_thread);
            updater_thread = NULL;
        }
    }
}

static bool
split_https_url(const char *url, char host[128], char *path, size_t path_size) {
    if (!sc_updater_url_allowed(url) || !path || !path_size) {
        return false;
    }
    const char *h = url + 8;
    const char *end = h;
    while (*end && *end != '/' && *end != '?' && *end != '#') {
        ++end;
    }
    const char *colon = memchr(h, ':', (size_t) (end - h));
    size_t hlen = colon ? (size_t) (colon - h) : (size_t) (end - h);
    if (!copy_bounded(host, 128, h, hlen)) {
        return false;
    }
    if (*end == '/') {
        const char *frag = strchr(end, '#');
        size_t plen = frag ? (size_t) (frag - end) : strlen(end);
        return copy_bounded(path, path_size, end, plen);
    }
    if (*end == '?') {
        const char *frag = strchr(end, '#');
        size_t qlen = frag ? (size_t) (frag - end) : strlen(end);
        if (qlen + 1 >= path_size) {
            return false;
        }
        path[0] = '/';
        memcpy(path + 1, end, qlen);
        path[qlen + 1] = '\0';
        return true;
    }
    return copy_bounded(path, path_size, "/", 1);
}

static bool
query_redirect_location(HINTERNET req, char *out_url, size_t out_size) {
    if (!out_url || !out_size) {
        return false;
    }
    DWORD bytes = 0;
    WinHttpQueryHeaders(req, WINHTTP_QUERY_LOCATION,
                        WINHTTP_HEADER_NAME_BY_INDEX, NULL, &bytes,
                        WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || !bytes
            || bytes > out_size * sizeof(wchar_t)) {
        return false;
    }
    wchar_t *wide = malloc(bytes + sizeof(wchar_t));
    if (!wide) {
        return false;
    }
    bool ok = false;
    DWORD actual_bytes = bytes + sizeof(wchar_t);
    if (WinHttpQueryHeaders(req, WINHTTP_QUERY_LOCATION,
                            WINHTTP_HEADER_NAME_BY_INDEX, wide, &actual_bytes,
                            WINHTTP_NO_HEADER_INDEX)) {
        size_t wlen = actual_bytes / sizeof(wchar_t);
        wide[wlen] = L'\0';
        char *utf8 = sc_str_from_wchars(wide);
        if (utf8) {
            ok = copy_bounded(out_url, out_size, utf8, strlen(utf8));
            free(utf8);
        }
    }
    free(wide);
    return ok;
}

static bool
http_get(const char *start_url, const wchar_t *extra_headers,
         char **out_buf, size_t *out_len, HANDLE out_file,
         size_t max_bytes, char *err, size_t err_size) {
    char *current_url = malloc(SC_UPDATER_MAX_URL_LEN);
    char *next_url = malloc(SC_UPDATER_MAX_URL_LEN);
    char *path = malloc(SC_UPDATER_MAX_URL_LEN);
    if (!current_url || !next_url || !path) {
        free(current_url);
        free(next_url);
        free(path);
        set_err(err, err_size, "Out of memory");
        return false;
    }
    if (!copy_bounded(current_url, SC_UPDATER_MAX_URL_LEN, start_url,
                      strlen(start_url))) {
        free(current_url);
        free(next_url);
        free(path);
        set_err(err, err_size, "Update URL too long");
        return false;
    }

    HINTERNET session = WinHttpOpen(L"scrcpy-tray/" L"" SCRCPY_TRAY_VERSION,
                                    WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        session = WinHttpOpen(L"scrcpy-tray/" L"" SCRCPY_TRAY_VERSION,
                              WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                              WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!session) {
        free(current_url);
        free(next_url);
        free(path);
        set_err(err, err_size, "Failed to initialize WinHTTP");
        return false;
    }
    WinHttpSetTimeouts(session, 10000, 10000, 15000, 30000);

    bool ok = false;
    char *mem = NULL;
    size_t total = 0;
    size_t cap = 0;

    for (int hop = 0; hop <= SC_UPDATER_MAX_REDIRECTS; ++hop) {
        if (atomic_load(&updater_cancel)) {
            set_err(err, err_size, "Update cancelled");
            goto end;
        }
        char host[128];
        if (!split_https_url(current_url, host, path, SC_UPDATER_MAX_URL_LEN)) {
            set_err(err, err_size, "Blocked untrusted update URL");
            goto end;
        }
        wchar_t *whost = sc_str_to_wchars(host);
        wchar_t *wpath = sc_str_to_wchars(path);
        if (!whost || !wpath) {
            free(whost);
            free(wpath);
            set_err(err, err_size, "Out of memory");
            goto end;
        }
        HINTERNET conn = WinHttpConnect(session, whost,
                                        INTERNET_DEFAULT_HTTPS_PORT, 0);
        HINTERNET req = conn ? WinHttpOpenRequest(conn, L"GET", wpath, NULL,
                                                  WINHTTP_NO_REFERER,
                                                  WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                  WINHTTP_FLAG_SECURE) : NULL;
        free(whost);
        free(wpath);
        if (!req) {
            if (conn) {
                WinHttpCloseHandle(conn);
            }
            set_err(err, err_size, "Failed to open HTTPS request");
            goto end;
        }
        DWORD disable_redir = WINHTTP_DISABLE_REDIRECTS;
        WinHttpSetOption(req, WINHTTP_OPTION_DISABLE_FEATURE,
                         &disable_redir, sizeof(disable_redir));

        BOOL sent = WinHttpSendRequest(req, extra_headers,
                                       extra_headers ? (DWORD) -1 : 0,
                                       WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
        BOOL recvd = sent && WinHttpReceiveResponse(req, NULL);
        if (!recvd) {
            DWORD code = GetLastError();
            WinHttpCloseHandle(req);
            WinHttpCloseHandle(conn);
            snprintf(err, err_size, "Network error (%lu)", code);
            goto end;
        }
        DWORD status = 0, st_size = sizeof(status);
        if (!WinHttpQueryHeaders(req,
                                 WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &status,
                                 &st_size, WINHTTP_NO_HEADER_INDEX)) {
            WinHttpCloseHandle(req);
            WinHttpCloseHandle(conn);
            set_err(err, err_size, "Failed to read HTTP status");
            goto end;
        }
        if (status == 301 || status == 302 || status == 303
                || status == 307 || status == 308) {
            bool has_loc = query_redirect_location(req, next_url,
                                                   SC_UPDATER_MAX_URL_LEN);
            WinHttpCloseHandle(req);
            WinHttpCloseHandle(conn);
            if (!has_loc) {
                set_err(err, err_size, "Invalid redirect response");
                goto end;
            }
            if (next_url[0] == '/') {
                char resolved[SC_UPDATER_MAX_URL_LEN];
                int n = snprintf(resolved, sizeof(resolved),
                                 "https://%s%s", host, next_url);
                if (n <= 0 || (size_t) n >= sizeof(resolved)) {
                    set_err(err, err_size, "Redirect URL too long");
                    goto end;
                }
                copy_bounded(next_url, SC_UPDATER_MAX_URL_LEN,
                             resolved, (size_t) n);
            }
            if (!sc_updater_url_allowed(next_url)) {
                set_err(err, err_size, "Redirect to untrusted host blocked");
                goto end;
            }
            copy_bounded(current_url, SC_UPDATER_MAX_URL_LEN,
                         next_url, strlen(next_url));
            extra_headers = NULL;
            continue;
        }
        if (status != 200) {
            WinHttpCloseHandle(req);
            WinHttpCloseHandle(conn);
            snprintf(err, err_size, "GitHub returned HTTP %lu", status);
            goto end;
        }

        unsigned char chunk[16384];
        for (;;) {
            if (atomic_load(&updater_cancel)) {
                WinHttpCloseHandle(req);
                WinHttpCloseHandle(conn);
                set_err(err, err_size, "Update cancelled");
                goto end;
            }
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(req, &avail)) {
                WinHttpCloseHandle(req);
                WinHttpCloseHandle(conn);
                set_err(err, err_size, "Download interrupted");
                goto end;
            }
            if (!avail) {
                break;
            }
            if (avail > sizeof(chunk)) {
                avail = sizeof(chunk);
            }
            DWORD read = 0;
            if (!WinHttpReadData(req, chunk, avail, &read)) {
                WinHttpCloseHandle(req);
                WinHttpCloseHandle(conn);
                set_err(err, err_size, "Failed reading response body");
                goto end;
            }
            if (!read) {
                break;
            }
            if (total + read > max_bytes) {
                WinHttpCloseHandle(req);
                WinHttpCloseHandle(conn);
                set_err(err, err_size, "Response exceeded safety limit");
                goto end;
            }
            if (out_file != INVALID_HANDLE_VALUE) {
                DWORD written = 0;
                if (!WriteFile(out_file, chunk, read, &written, NULL)
                        || written != read) {
                    WinHttpCloseHandle(req);
                    WinHttpCloseHandle(conn);
                    set_err(err, err_size, "Failed writing installer file");
                    goto end;
                }
            } else {
                if (total + read + 1 > cap) {
                    size_t new_cap = cap ? cap * 2 : 8192;
                    while (new_cap < total + read + 1) {
                        new_cap *= 2;
                    }
                    if (new_cap > max_bytes + 1) {
                        new_cap = max_bytes + 1;
                    }
                    char *tmp = realloc(mem, new_cap);
                    if (!tmp) {
                        WinHttpCloseHandle(req);
                        WinHttpCloseHandle(conn);
                        set_err(err, err_size, "Out of memory");
                        goto end;
                    }
                    mem = tmp;
                    cap = new_cap;
                }
                memcpy(mem + total, chunk, read);
            }
            total += read;
        }
        WinHttpCloseHandle(req);
        WinHttpCloseHandle(conn);
        if (out_buf) {
            if (!mem) {
                mem = calloc(1, 1);
                if (!mem) {
                    set_err(err, err_size, "Out of memory");
                    goto end;
                }
            }
            mem[total] = '\0';
            *out_buf = mem;
            mem = NULL;
        }
        if (out_len) {
            *out_len = total;
        }
        ok = true;
        break;
    }

    if (!ok && (!err || !*err)) {
        set_err(err, err_size, "Too many redirects");
    }

end:
    free(mem);
    free(path);
    free(next_url);
    free(current_url);
    WinHttpCloseHandle(session);
    return ok;
}

static void
push_check_result(struct sc_update_check_result *res) {
    if (!sc_push_event_with_data(SC_EVENT_UPDATE_CHECK_RESULT, res)) {
        free(res);
    }
}

static void
push_download_failed(const char *msg) {
    struct sc_update_failed_result *fail = calloc(1, sizeof(*fail));
    if (!fail) {
        return;
    }
    set_err(fail->error, sizeof(fail->error), msg);
    if (!sc_push_event_with_data(SC_EVENT_UPDATE_FAILED, fail)) {
        free(fail);
    }
}

static DWORD WINAPI
check_thread_proc(LPVOID arg) {
    bool manual = (bool) (uintptr_t) arg;
    struct sc_update_check_result *res = calloc(1, sizeof(*res));
    if (!res) {
        track_thread_done();
        return 1;
    }
    res->manual = manual;

    char api_url[256];
    snprintf(api_url, sizeof(api_url),
             "https://api.github.com/repos/%s/releases/latest",
             SCRCPY_TRAY_GITHUB_REPO);
    char *body = NULL;
    size_t body_len = 0;
    const wchar_t *headers =
        L"Accept: application/vnd.github+json\r\n"
        L"X-GitHub-Api-Version: 2022-11-28\r\n";

    if (!http_get(api_url, headers, &body, &body_len, INVALID_HANDLE_VALUE,
                  SC_UPDATER_MAX_API_BYTES, res->error, sizeof(res->error))) {
        goto done;
    }
    if (!sc_updater_parse_release_json(body, body_len, &res->info)) {
        set_err(res->error, sizeof(res->error),
                "Could not parse release metadata");
        goto done;
    }
    struct sc_semver current, remote;
    if (!sc_semver_parse(SCRCPY_TRAY_VERSION, &current)
            || !sc_semver_parse(res->info.version, &remote)) {
        set_err(res->error, sizeof(res->error), "Invalid version format");
        goto done;
    }
    res->ok = true;
    res->available = sc_semver_compare(&remote, &current) > 0;

done:
    free(body);
    track_thread_done();
    if (!atomic_load(&updater_cancel)) {
        push_check_result(res);
    } else {
        free(res);
    }
    return 0;
}

static DWORD WINAPI
download_thread_proc(LPVOID arg) {
    struct sc_update_info *info = arg;
    char err[160] = {0};
    char expected[65] = {0};
    wchar_t temp_dir[MAX_PATH] = {0};
    wchar_t part_path[MAX_PATH] = {0};
    wchar_t final_path[MAX_PATH] = {0};
    HANDLE file = INVALID_HANDLE_VALUE;
    bool part_created = false;

    if (!sc_updater_url_allowed(info->installer_url)) {
        set_err(err, sizeof(err), "Installer URL is not from GitHub");
        goto fail;
    }

    if (strlen(info->expected_sha256) == 64) {
        copy_bounded(expected, sizeof(expected), info->expected_sha256, 64);
    } else if (*info->checksums_url) {
        if (!sc_updater_url_allowed(info->checksums_url)) {
            set_err(err, sizeof(err), "Checksums URL is not from GitHub");
            goto fail;
        }
        char *sums = NULL;
        size_t sums_len = 0;
        if (!http_get(info->checksums_url, NULL, &sums, &sums_len,
                      INVALID_HANDLE_VALUE, SC_UPDATER_MAX_SUMS_BYTES,
                      err, sizeof(err))) {
            goto fail;
        }
        bool found = sc_updater_parse_sha256sums(sums, info->installer_name,
                                                 expected);
        free(sums);
        if (!found) {
            set_err(err, sizeof(err),
                    "Installer checksum missing from SHA256SUMS.txt");
            goto fail;
        }
    } else {
        set_err(err, sizeof(err), "Release has no SHA-256 checksum");
        goto fail;
    }

    DWORD tlen = GetTempPathW(MAX_PATH, temp_dir);
    if (!tlen || tlen >= MAX_PATH - 48) {
        set_err(err, sizeof(err), "Temp path unavailable");
        goto fail;
    }
    wchar_t update_dir[MAX_PATH];
    int dn = swprintf(update_dir, MAX_PATH, L"%lsscrcpy-tray-update", temp_dir);
    if (dn <= 0 || dn >= MAX_PATH) {
        set_err(err, sizeof(err), "Update directory path too long");
        goto fail;
    }
    CreateDirectoryW(update_dir, NULL);

    wchar_t *wname = sc_str_to_wchars(info->installer_name);
    if (!wname) {
        set_err(err, sizeof(err), "Invalid installer filename");
        goto fail;
    }
    int pn = swprintf(part_path, MAX_PATH, L"%ls\\%ls.part", update_dir, wname);
    int fn = swprintf(final_path, MAX_PATH, L"%ls\\%ls", update_dir, wname);
    free(wname);
    if (pn <= 0 || pn >= MAX_PATH || fn <= 0 || fn >= MAX_PATH) {
        set_err(err, sizeof(err), "Installer path too long");
        goto fail;
    }

    file = CreateFileW(part_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        set_err(err, sizeof(err), "Failed to create temporary installer");
        goto fail;
    }
    part_created = true;
    if (!http_get(info->installer_url, NULL, NULL, NULL, file,
                  SC_UPDATER_MAX_INSTALLER_BYTES, err, sizeof(err))) {
        CloseHandle(file);
        file = INVALID_HANDLE_VALUE;
        goto fail;
    }
    CloseHandle(file);
    file = INVALID_HANDLE_VALUE;

    char actual[65] = {0};
    if (!sc_updater_sha256_file(part_path, actual)) {
        set_err(err, sizeof(err), "Failed to compute installer SHA-256");
        goto fail;
    }
    if (strcmp(actual, expected) != 0) {
        set_err(err, sizeof(err), "Installer SHA-256 verification failed");
        goto fail;
    }
    if (!MoveFileExW(part_path, final_path,
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        set_err(err, sizeof(err), "Failed to finalize installer file");
        goto fail;
    }
    part_created = false;

    free(info);
    track_thread_done();
    if (!atomic_load(&updater_cancel)) {
        char *utf8 = sc_str_from_wchars(final_path);
        struct sc_update_download_result *done = calloc(1, sizeof(*done));
        if (!utf8 || !done || !copy_bounded(done->installer_path,
                                            sizeof(done->installer_path),
                                            utf8, strlen(utf8))) {
            free(utf8);
            free(done);
            push_download_failed("Installer path conversion failed");
        } else {
            free(utf8);
            if (!sc_push_event_with_data(SC_EVENT_UPDATE_DOWNLOADED, done)) {
                free(done);
            }
        }
    }
    return 0;

fail:
    if (file != INVALID_HANDLE_VALUE) {
        CloseHandle(file);
    }
    if (part_created) {
        DeleteFileW(part_path);
    }
    free(info);
    track_thread_done();
    if (!atomic_load(&updater_cancel)) {
        push_download_failed(err);
    }
    return 1;
}

static bool
spawn_worker(LPTHREAD_START_ROUTINE proc, LPVOID arg) {
    AcquireSRWLockExclusive(&updater_lock);
    cleanup_finished_thread_locked();
    if (atomic_load(&updater_busy) || updater_thread) {
        ReleaseSRWLockExclusive(&updater_lock);
        return false;
    }
    atomic_store(&updater_cancel, false);
    atomic_store(&updater_busy, true);
    HANDLE h = CreateThread(NULL, 0, proc, arg, 0, NULL);
    if (!h) {
        atomic_store(&updater_busy, false);
        ReleaseSRWLockExclusive(&updater_lock);
        return false;
    }
    updater_thread = h;
    ReleaseSRWLockExclusive(&updater_lock);
    return true;
}

bool
sc_updater_check_async(bool manual) {
    return spawn_worker(check_thread_proc, (LPVOID) (uintptr_t) manual);
}

bool
sc_updater_download_async(const struct sc_update_info *info) {
    if (!info || !*info->installer_url || !*info->installer_name) {
        return false;
    }
    struct sc_update_info *copy = malloc(sizeof(*copy));
    if (!copy) {
        return false;
    }
    *copy = *info;
    if (!spawn_worker(download_thread_proc, copy)) {
        free(copy);
        return false;
    }
    return true;
}

bool
sc_updater_launch_installer(const char *installer_path) {
    if (!installer_path || !*installer_path) {
        return false;
    }
    wchar_t exe_path[MAX_PATH];
    DWORD len = GetModuleFileNameW(NULL, exe_path, MAX_PATH);
    if (!len || len >= MAX_PATH) {
        return false;
    }
    wchar_t *slash = wcsrchr(exe_path, L'\\');
    if (!slash) {
        return false;
    }
    *slash = L'\0';

    wchar_t *winst = sc_str_to_wchars(installer_path);
    if (!winst) {
        return false;
    }
    // NSIS requires /D= to be the final unquoted parameter.
    size_t cmd_cap = wcslen(winst) + wcslen(exe_path) + 64;
    wchar_t *cmd = malloc(cmd_cap * sizeof(*cmd));
    if (!cmd) {
        free(winst);
        return false;
    }
    swprintf(cmd, cmd_cap, L"\"%ls\" /S /RELAUNCH /D=%ls", winst, exe_path);
    free(winst);

    STARTUPINFOW si = {.cb = sizeof(si)};
    PROCESS_INFORMATION pi = {0};
    BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL,
                             &si, &pi);
    free(cmd);
    if (!ok) {
        LOGE("Failed to launch installer: %lu", GetLastError());
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

void
sc_updater_shutdown(void) {
    atomic_store(&updater_cancel, true);
    AcquireSRWLockExclusive(&updater_lock);
    HANDLE h = updater_thread;
    updater_thread = NULL;
    ReleaseSRWLockExclusive(&updater_lock);
    if (h) {
        WaitForSingleObject(h, 5000);
        CloseHandle(h);
    }
}

#endif // !SC_TEST
#endif // _WIN32
