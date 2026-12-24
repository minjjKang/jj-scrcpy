#ifndef SC_UPDATER_H
#define SC_UPDATER_H

#include "common.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct sc_semver {
    uint32_t major;
    uint32_t minor;
    uint32_t patch;
    bool prerelease;
};

struct sc_update_info {
    char version[32];
    char tag[36];
    char html_url[256];
    char installer_name[128];
    char installer_url[512];
    char checksums_url[512];
    char expected_sha256[65];
};

struct sc_update_check_result {
    bool ok;
    bool available;
    bool manual;
    char error[128];
    struct sc_update_info info;
};

struct sc_update_download_result {
    char installer_path[512];
};

struct sc_update_failed_result {
    char error[160];
};

bool
sc_semver_parse(const char *s, struct sc_semver *out);

int
sc_semver_compare(const struct sc_semver *a, const struct sc_semver *b);

bool
sc_updater_parse_release_json(const char *json, size_t len,
                              struct sc_update_info *out);

bool
sc_updater_parse_sha256sums(const char *text, const char *filename,
                            char out_hex[65]);

bool
sc_updater_url_allowed(const char *url);

#ifdef _WIN32
bool
sc_updater_sha256_file(const wchar_t *path, char out_hex[65]);

bool
sc_updater_check_async(bool manual);

bool
sc_updater_download_async(const struct sc_update_info *info);

bool
sc_updater_launch_installer(const char *installer_path);

void
sc_updater_shutdown(void);
#endif

#endif
