#include "adb/adb_tracker.h"

#include <assert.h>
#include <string.h>

#ifdef NDEBUG
#error Assertions required
#endif

int
main(void) {
    struct sc_adb_device_list l;
    assert(sc_adb_parse_track_devices("", 0, &l) && !l.count);
    sc_adb_device_list_destroy(&l);
    assert(sc_adb_parse_track_devices("usb\tdevice!", 10, &l));
    assert(l.count == 1 && !l.items[0].is_tcpip);
    assert(sc_adb_state_online(l.items[0].state));
    sc_adb_device_list_destroy(&l);
    const char data[] = "\r\nbogus\nusb\tdevice\r\n\nb\toffline\n"
                        "c\tunauthorized\n192.168.1.10:5555\tdevice\r\n";
    assert(sc_adb_parse_track_devices(data, sizeof(data) - 1, &l));
    assert(l.count == 4 && !strcmp(l.items[1].state, "offline"));
    assert(!sc_adb_state_online(l.items[2].state));
    assert(!strcmp(l.items[2].state, "unauthorized"));
    assert(l.items[3].is_tcpip);
    const char extra[] = "192.168.1.10:5555 device model:Pixel_9 device:tokay "
                         "transport_id:123\r\nusb device model:ABC\n";
    sc_adb_enrich_from_devices_long(extra, sizeof(extra) - 1, &l);
    assert(!strcmp(l.items[0].model, "ABC"));
    assert(!strcmp(l.items[3].model, "Pixel 9"));
    assert(!strcmp(l.items[3].device, "tokay"));
    assert(l.items[3].transport_id == 123);
    sc_adb_device_list_destroy(&l);
    char oversized[256];
    memset(oversized, 'a', sizeof(oversized));
    memcpy(oversized + 249, "\tdevice", 7);
    assert(sc_adb_parse_track_devices(oversized, sizeof(oversized), &l));
    assert(!l.count);
    sc_adb_device_list_destroy(&l);
    const char spaced[] = "my phone\tdevice\n\tdevice\n";
    assert(sc_adb_parse_track_devices(spaced, sizeof(spaced) - 1, &l));
    assert(l.count == 1 && !strcmp(l.items[0].serial, "my phone"));
    const char padded[] = "my phone      device model:Example\n";
    sc_adb_enrich_from_devices_long(padded, sizeof(padded) - 1, &l);
    assert(!strcmp(l.items[0].model, "Example"));
    sc_adb_device_list_destroy(&l);
    return 0;
}
