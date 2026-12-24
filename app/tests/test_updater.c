#include "common.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
# include <windows.h>
#endif

#include "sys/win/updater.h"

static void
test_semver(void) {
    struct sc_semver a, b;
    assert(sc_semver_parse("v1.2.3", &a));
    assert(a.major == 1 && a.minor == 2 && a.patch == 3 && !a.prerelease);
    assert(sc_semver_parse("1.2.10", &b));
    assert(sc_semver_compare(&a, &b) < 0);
    assert(sc_semver_compare(&b, &a) > 0);
    assert(sc_semver_compare(&a, &a) == 0);

    assert(sc_semver_parse("V2.0.0-rc.1", &a));
    assert(sc_semver_parse("2.0.0", &b));
    assert(a.prerelease && !b.prerelease);
    assert(sc_semver_compare(&a, &b) < 0);

    assert(!sc_semver_parse("", &a));
    assert(!sc_semver_parse("1.2", &a));
    assert(!sc_semver_parse("v1.2.x", &a));
    assert(!sc_semver_parse("1.2.3-", &a));
    assert(!sc_semver_parse("1.2.3 foo", &a));
}

static void
test_release_json(void) {
    const char *json =
        "{"
        "  \"tag_name\": \"v1.2.0\","
        "  \"html_url\": \"https://github.com/minjjKang/scrcpy-tray/releases/tag/v1.2.0\","
        "  \"draft\": false,"
        "  \"prerelease\": false,"
        "  \"assets\": ["
        "    {"
        "      \"name\": \"scrcpy-tray-v1.2.0-win64-portable.zip\","
        "      \"browser_download_url\": \"https://github.com/minjjKang/scrcpy-tray/releases/download/v1.2.0/scrcpy-tray-v1.2.0-win64-portable.zip\""
        "    },"
        "    {"
        "      \"name\": \"scrcpy-tray-Setup-v1.2.0-win64.exe\","
        "      \"browser_download_url\": \"https:\\/\\/github.com\\/minjjKang\\/scrcpy-tray\\/releases\\/download\\/v1.2.0\\/scrcpy-tray-Setup-v1.2.0-win64.exe\","
        "      \"digest\": \"sha256:0123456789ABCDEF0123456789abcdef0123456789abcdef0123456789abcdef\""
        "    },"
        "    {"
        "      \"name\": \"SHA256SUMS.txt\","
        "      \"browser_download_url\": \"https://github.com/minjjKang/scrcpy-tray/releases/download/v1.2.0/SHA256SUMS.txt\""
        "    }"
        "  ]"
        "}";
    struct sc_update_info info;
    assert(sc_updater_parse_release_json(json, strlen(json), &info));
    assert(strcmp(info.tag, "v1.2.0") == 0);
    assert(strcmp(info.version, "1.2.0") == 0);
    assert(strcmp(info.installer_name,
                  "scrcpy-tray-Setup-v1.2.0-win64.exe") == 0);
    assert(strcmp(info.installer_url,
                  "https://github.com/minjjKang/scrcpy-tray/releases/download/v1.2.0/scrcpy-tray-Setup-v1.2.0-win64.exe") == 0);
    assert(strcmp(info.checksums_url,
                  "https://github.com/minjjKang/scrcpy-tray/releases/download/v1.2.0/SHA256SUMS.txt") == 0);
    assert(strcmp(info.expected_sha256,
                  "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef") == 0);

    const char *draft =
        "{\"tag_name\":\"v9.9.9\",\"draft\":true,\"prerelease\":false,"
        "\"assets\":[{\"name\":\"scrcpy-tray-Setup-v9.9.9-win64.exe\","
        "\"browser_download_url\":\"https://github.com/a/b\"}]}";
    assert(!sc_updater_parse_release_json(draft, strlen(draft), &info));

    const char *pre =
        "{\"tag_name\":\"v9.9.9\",\"draft\":false,\"prerelease\":true,"
        "\"assets\":[{\"name\":\"scrcpy-tray-Setup-v9.9.9-win64.exe\","
        "\"browser_download_url\":\"https://github.com/a/b\"}]}";
    assert(!sc_updater_parse_release_json(pre, strlen(pre), &info));

    const char *no_exe =
        "{\"tag_name\":\"v1.0.1\",\"draft\":false,\"prerelease\":false,"
        "\"assets\":[{\"name\":\"SHA256SUMS.txt\","
        "\"browser_download_url\":\"https://github.com/a/b\"}]}";
    assert(!sc_updater_parse_release_json(no_exe, strlen(no_exe), &info));
}

static void
test_sha256sums(void) {
    const char *text =
        "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA  scrcpy-tray-v1.0.0-win64-portable.zip\r\n"
        "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb *scrcpy-tray-Setup-v1.0.0-win64.exe\r\n"
        "not-a-hash  broken.exe\n";
    char hex[65];
    assert(sc_updater_parse_sha256sums(
        text, "scrcpy-tray-Setup-v1.0.0-win64.exe", hex));
    assert(strcmp(hex,
        "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb") == 0);
    assert(sc_updater_parse_sha256sums(
        text, "scrcpy-tray-v1.0.0-win64-portable.zip", hex));
    assert(strcmp(hex,
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa") == 0);
    assert(!sc_updater_parse_sha256sums(text, "missing.exe", hex));
    assert(!sc_updater_parse_sha256sums(text, "broken.exe", hex));
}

static void
test_url_allowlist(void) {
    assert(sc_updater_url_allowed("https://api.github.com/repos/minjjKang/scrcpy-tray/releases/latest"));
    assert(sc_updater_url_allowed("https://github.com/minjjKang/scrcpy-tray/releases/download/v1.0.0/a.exe"));
    assert(sc_updater_url_allowed("https://objects.githubusercontent.com/file"));
    assert(sc_updater_url_allowed("https://release-assets.githubusercontent.com/file"));
    assert(sc_updater_url_allowed("https://GITHUB.COM:443/a"));

    assert(!sc_updater_url_allowed("http://github.com/a"));
    assert(!sc_updater_url_allowed("https://github.com.evil.com/a"));
    assert(!sc_updater_url_allowed("https://evil.com/github.com"));
    assert(!sc_updater_url_allowed("https://user@github.com/a"));
    assert(!sc_updater_url_allowed("https://github.com:8443/a"));
    assert(!sc_updater_url_allowed(""));

    // Realistic signed GitHub release-assets CDN redirect URL (> 1000 chars).
    char long_url[1400];
    const char *prefix =
        "https://release-assets.githubusercontent.com/github-production-release-asset/123456789/test?sig=";
    size_t plen = strlen(prefix);
    memcpy(long_url, prefix, plen);
    memset(long_url + plen, 'a', 1100);
    long_url[plen + 1100] = '\0';
    assert(strlen(long_url) > 1024);
    assert(sc_updater_url_allowed(long_url));
}

#ifdef _WIN32
static void
test_sha256_file(void) {
    wchar_t dir[MAX_PATH], path[MAX_PATH];
    assert(GetTempPathW(MAX_PATH, dir) > 0);
    assert(GetTempFileNameW(dir, L"sct", 0, path) > 0);
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    assert(f != INVALID_HANDLE_VALUE);
    DWORD written = 0;
    assert(WriteFile(f, "abc", 3, &written, NULL) && written == 3);
    CloseHandle(f);

    char hex[65];
    assert(sc_updater_sha256_file(path, hex));
    DeleteFileW(path);
    assert(strcmp(hex,
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
}
#endif

int
main(int argc, char *argv[]) {
    (void) argc;
    (void) argv;
    test_semver();
    test_release_json();
    test_sha256sums();
    test_url_allowlist();
#ifdef _WIN32
    test_sha256_file();
#endif
    return 0;
}
