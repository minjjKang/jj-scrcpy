#ifndef SC_APP_TRAY_H
#define SC_APP_TRAY_H

#include "scrcpy.h"

struct sc_tray_options {
    bool start_in_tray;
    bool allow_multiple;
    bool legacy;
    int smoke_test_ms;
};

enum scrcpy_exit_code scrcpy_tray_run(const struct scrcpy_options *options,
                                      const struct sc_tray_options *tray_opts);

#endif
