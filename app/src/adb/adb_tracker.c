#include "adb_tracker.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool
sc_adb_state_online(const char *state) {
    return state && !strcmp(state, "device");
}

void
sc_adb_device_list_destroy(struct sc_adb_device_list *list) {
    free(list->items);
    *list = (struct sc_adb_device_list) {0};
}

static char *
next_field(char **cursor) {
    char *start = *cursor + strspn(*cursor, " \t\r");
    if (!*start) {
        return NULL;
    }
    char *end = start + strcspn(start, " \t\r");
    if (*end) {
        *end++ = '\0';
    }
    *cursor = end;
    return start;
}

// A smart socket frame can contain at most 0xffff bytes. Tokenize a
// bounded copy so the input need not be writable or NUL-terminated.
static bool
parse(const char *payload, size_t len, struct sc_adb_device_list *list,
      bool enrich) {
    if (!len) {
        return true;
    }
    if (!payload || len > 0xffff || memchr(payload, 0, len)) {
        return false;
    }
    char *copy = malloc(len + 1);
    if (!copy) {
        return false;
    }
    memcpy(copy, payload, len);
    copy[len] = 0;
    size_t capacity = 0;
    char *line = copy;
    while (line) {
        char *next = strchr(line, '\n');
        if (next) {
            *next++ = 0;
        }
        char *cursor = line;
        line = next;
        // Short listings separate serials (which may contain spaces) with
        // a tab. Long listings pad the serial with spaces instead.
        char *tab = strchr(cursor, '\t');
        char *serial;
        if (tab) {
            serial = cursor;
            *tab = '\0';
            cursor = tab + 1;
        } else if (enrich) {
            size_t match = 0;
            for (size_t i = 0; i < list->count; ++i) {
                const char *candidate = list->items[i].serial;
                size_t n = strlen(candidate);
                if (n > match && !strncmp(cursor, candidate, n)
                        && cursor[n] == ' ') {
                    match = n;
                }
            }
            if (!match) {
                continue;
            }
            serial = cursor;
            cursor[match] = '\0';
            cursor += match + 1;
        } else {
            serial = next_field(&cursor);
        }
        char *state = next_field(&cursor);
        if (!serial || !*serial || !state
                || strlen(serial) >= sizeof(list->items->serial)
                || strlen(state) >= sizeof(list->items->state)) {
            continue;
        }
        if (!enrich) {
            if (list->count == capacity) {
                capacity = capacity ? capacity * 2 : 4;
                void *items = realloc(list->items, capacity * sizeof(*list->items));
                if (!items) {
                    free(copy);
                    sc_adb_device_list_destroy(list);
                    return false;
                }
                list->items = items;
            }
            struct sc_adb_entry *d = &list->items[list->count++];
            *d = (struct sc_adb_entry) {.is_tcpip = strchr(serial, ':') != NULL};
            strcpy(d->serial, serial);
            strcpy(d->state, state);
            continue;
        }

        for (size_t i = 0; i < list->count; ++i) {
            struct sc_adb_entry *d = &list->items[i];
            if (strcmp(d->serial, serial)) {
                continue;
            }
            char *field;
            while ((field = next_field(&cursor))) {
                if (!strncmp(field, "model:", 6)) {
                    snprintf(d->model, sizeof(d->model), "%s", field + 6);
                    for (char *p = d->model; *p; ++p) {
                        if (*p == '_') {
                            *p = ' ';
                        }
                    }
                } else if (!strncmp(field, "device:", 7)) {
                    snprintf(d->device, sizeof(d->device), "%s", field + 7);
                } else if (!strncmp(field, "transport_id:", 13)) {
                    d->transport_id = strtoull(field + 13, NULL, 10);
                }
            }
            break;
        }
    }
    free(copy);
    return true;
}

bool
sc_adb_parse_track_devices(const char *payload, size_t len,
                           struct sc_adb_device_list *out) {
    *out = (struct sc_adb_device_list) {0};
    return parse(payload, len, out, false);
}

void
sc_adb_enrich_from_devices_long(const char *payload, size_t len,
                                struct sc_adb_device_list *list) {
    parse(payload, len, list, true);
}

#ifndef SC_TEST
#include "adb.h"
#include "events.h"
#include "util/net_intr.h"

struct sc_adb_tracker {
    sc_thread thread;
    sc_mutex mutex;
    sc_cond wake;
    struct sc_intr *active; // one interruptor per subscription
    bool stopped;
    bool refresh;
    uint16_t port;
};

static char *
read_frame(struct sc_intr *intr, sc_socket sock, size_t *len) {
    char header[5] = {0};
    if (net_recv_all_intr(intr, sock, header, 4) != 4
            || strspn(header, "0123456789abcdefABCDEF") != 4) {
        return NULL;
    }
    *len = strtoul(header, NULL, 16);
    char *buf = malloc(*len + 1);
    if (!buf || (*len && net_recv_all_intr(intr, sock, buf, *len)
                         != (ssize_t) *len)) {
        free(buf);
        return NULL;
    }
    buf[*len] = 0;
    return buf;
}

static sc_socket
request(struct sc_intr *intr, uint16_t port, const char *cmd, bool track) {
    sc_socket sock = net_socket();
    if (!sock) {
        return SC_SOCKET_NONE;
    }
    if (!net_connect_intr(intr, sock, IPV4_LOCALHOST, port)) {
        net_close(sock);
        if (track && !sc_intr_is_interrupted(intr)) {
            sc_adb_start_server(intr, SC_ADB_SILENT);
        }
        return SC_SOCKET_NONE;
    }
    DWORD timeout = 2000;
    setsockopt(sock->socket, SOL_SOCKET, SO_RCVTIMEO,
               (const char *) &timeout, sizeof(timeout));
    char buf[64], status[4];
    int n = snprintf(buf, sizeof(buf), "%04x%s", (unsigned) strlen(cmd), cmd);
    if (n > 0 && n < (int) sizeof(buf)
            && net_send_all_intr(intr, sock, buf, n) == n
            && net_recv_all_intr(intr, sock, status, 4) == 4
            && !memcmp(status, "OKAY", 4)) {
        if (track) {
            timeout = 0; // block indefinitely between pushed updates
            setsockopt(sock->socket, SOL_SOCKET, SO_RCVTIMEO,
                       (const char *) &timeout, sizeof(timeout));
        }
        return sock;
    }
    net_close(sock);
    return SC_SOCKET_NONE;
}

static void
publish(struct sc_adb_device_list *list) {
    if (list && !sc_push_event_with_data(SC_EVENT_ADB_DEVICES_UPDATED, list)) {
        sc_adb_device_list_destroy(list);
        free(list);
    }
}

static bool
subscribe(struct sc_intr *intr, uint16_t port) {
    sc_socket track = request(intr, port, "host:track-devices", true);
    if (!track) {
        return false;
    }
    bool received = false;
    size_t len;
    char *frame;
    while ((frame = read_frame(intr, track, &len))) {
        struct sc_adb_device_list *list = malloc(sizeof(*list));
        bool ok = list && sc_adb_parse_track_devices(frame, len, list);
        free(frame);
        if (!ok) {
            free(list);
            break;
        }
        received = true;
        sc_socket query = request(intr, port, "host:devices-l", false);
        if (query) {
            frame = read_frame(intr, query, &len);
            if (frame) {
                sc_adb_enrich_from_devices_long(frame, len, list);
                free(frame);
            }
            net_close(query);
        }
        publish(list);
    }
    net_close(track);
    return received;
}

static int
run_tracker(void *userdata) {
    struct sc_adb_tracker *t = userdata;
    static const int delays[] = {500, 1000, 2000, 5000};
    unsigned attempt = 0;
    bool have_snapshot = false;
    sc_mutex_lock(&t->mutex);
    while (!t->stopped) {
        struct sc_intr intr;
        if (!sc_intr_init(&intr)) {
            break;
        }
        t->refresh = false;
        t->active = &intr;
        sc_mutex_unlock(&t->mutex);

        bool received = subscribe(&intr, t->port);
        have_snapshot |= received;

        sc_mutex_lock(&t->mutex);
        t->active = NULL;
        sc_intr_destroy(&intr);
        if (received || t->refresh) {
            attempt = 0;
        }
        if (!t->refresh && !t->stopped) {
            // Invalidate a stale online snapshot if the daemon goes away.
            if (have_snapshot) {
                publish(calloc(1, sizeof(struct sc_adb_device_list)));
                have_snapshot = false;
            }
            sc_tick until = sc_tick_now() + SC_TICK_FROM_MS(delays[attempt]);
            if (attempt + 1 < ARRAY_LEN(delays)) {
                ++attempt;
            }
            while (!t->refresh && !t->stopped
                    && sc_cond_timedwait(&t->wake, &t->mutex, until)) {
            }
        }
    }
    sc_mutex_unlock(&t->mutex);
    return 0;
}

struct sc_adb_tracker *
sc_adb_tracker_start(void) {
    struct sc_adb_tracker *t = calloc(1, sizeof(*t));
    if (!t || !sc_mutex_init(&t->mutex)) {
        free(t);
        return NULL;
    }
    const char *env = getenv("ANDROID_ADB_SERVER_PORT");
    unsigned long port = env && !env[strspn(env, "0123456789")]
                       ? strtoul(env, NULL, 10) : 0;
    t->port = port && port <= 65535 ? port : 5037;
    if (sc_cond_init(&t->wake)) {
        if (sc_thread_create(&t->thread, run_tracker, "adb-tracker", t)) {
            return t;
        }
        sc_cond_destroy(&t->wake);
    }
    sc_mutex_destroy(&t->mutex);
    free(t);
    return NULL;
}

void
sc_adb_tracker_refresh(struct sc_adb_tracker *t) {
    sc_mutex_lock(&t->mutex);
    t->refresh = true;
    if (t->active) {
        // net_interrupt closes the registered WinSock handle exactly once.
        sc_intr_interrupt(t->active);
    }
    sc_cond_signal(&t->wake);
    sc_mutex_unlock(&t->mutex);
}

void
sc_adb_tracker_stop(struct sc_adb_tracker *t) {
    sc_mutex_lock(&t->mutex);
    t->stopped = true;
    sc_mutex_unlock(&t->mutex);
    sc_adb_tracker_refresh(t);
    sc_thread_join(&t->thread, NULL);
    sc_cond_destroy(&t->wake);
    sc_mutex_destroy(&t->mutex);
    free(t);
}
#endif
