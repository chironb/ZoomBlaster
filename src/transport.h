/* ZoomBlaster: the USB cable, as an interface.
 *
 * Everything above this line of the program only ever talks to the adapter
 * through these few functions. The real version is transport_libusb.c; the
 * tests plug in a simulated adapter and drive instead.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ZB_TRANSPORT_H
#define ZB_TRANSPORT_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

typedef enum zb_result {
    ZB_OK = 0,
    ZB_TIMEOUT = -1,        /* no answer in the time allowed */
    ZB_STALLED = -2,        /* the adapter refused, or abandoned the command */
    ZB_GONE = -3,           /* unplugged, or it restarted */
    ZB_USB_ERROR = -4,      /* anything else that went wrong on USB */
    ZB_CANCELLED = -5,      /* Ctrl+C */
    ZB_BUSY = -6,           /* another program has the adapter open */
    ZB_NOT_FOUND = -7,      /* no adapter plugged in */
    ZB_NO_DRIVER = -8,      /* plugged in, but Windows has no driver for it */
    ZB_WRONG_ADAPTER = -9,  /* firmware too old or too new */
    ZB_DRIVE_SILENT = -10,  /* the adapter works, the drive does not answer */
    ZB_DRIVE_ERROR = -11,   /* the drive answered with a DOS error */
    ZB_OUT_OF_MEMORY = -12,
    ZB_FILE_ERROR = -13,
    ZB_STUCK = -14          /* recovery was tried and did not help */
} zb_result;

typedef struct zb_transport zb_transport;
struct zb_transport {
    /* Bulk transfers return the number of bytes moved, or a negative zb_result. */
    int (*bulk_out)(zb_transport *transport, const uint8_t *data, int length, int timeout_ms);
    int (*bulk_in)(zb_transport *transport, uint8_t *data, int length, int timeout_ms);
    /* Control requests still get through when the adapter is stuck. */
    int (*control_in)(zb_transport *transport, uint8_t request, uint8_t *data, int length, int timeout_ms);
    int (*control_out)(zb_transport *transport, uint8_t request, int timeout_ms);
    int (*clear_stalls)(zb_transport *transport);
    void (*sleep_ms)(zb_transport *transport, int milliseconds);
    uint64_t (*now_ms)(zb_transport *transport);
    void (*close)(zb_transport *transport);
};

/* Opens the adapter. On failure returns NULL and explains why in *result. */
zb_transport *zb_transport_open(int adapter_number, zb_result *result);

/* Set by Ctrl+C; every wait notices it promptly. */
extern volatile int zb_cancel_requested;
/* While this is set, Ctrl+C has to wait: something is being finished that
 * would leave a mess if it were cut off. Only for steps that end soon. */
extern bool zb_cancel_postponed;
#define zb_cancel_now (zb_cancel_requested && !zb_cancel_postponed)

/* If set, called several times a second during long waits, to show progress. */
extern void (*zb_on_wait)(void);
#endif
