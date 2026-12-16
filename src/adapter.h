/* ZoomBlaster: the ZoomFloppy adapter, and how to get it unstuck.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ZB_ADAPTER_H
#define ZB_ADAPTER_H
#include "transport.h"
#include <stdbool.h>

/* Wires of the serial bus, as the adapter numbers them. */
enum { ZB_WIRE_DATA = 1, ZB_WIRE_CLOCK = 2, ZB_WIRE_ATN = 4 };
/* On an IEEE-488 bus the same question gives these instead. */
enum { ZB_LINE_NDAC = 1, ZB_LINE_NRFD = 2 };

typedef struct zb_adapter {
    zb_transport *transport;
    int firmware_version;
    bool is_ieee488;             /* it found an IEEE-488 drive when plugged in */
    bool needs_recovery;         /* the last command never finished */
    bool was_interrupted;        /* an earlier program had left it stuck */
    bool is_resting;             /* told that nothing is going on; see zb_adapter_rest */
    int recoveries;              /* how often it had to be unstuck */
} zb_adapter;

zb_result zb_adapter_open(zb_adapter *adapter, int adapter_number);
void zb_adapter_close(zb_adapter *adapter);

/* Frees a stuck adapter and resets the drives, then proves that the adapter
 * answers again. Works while a command hangs, with nothing unplugged. */
zb_result zb_adapter_recover(zb_adapter *adapter, const char *reason);
zb_result zb_adapter_reset_drives(zb_adapter *adapter);

/* For a program that keeps the adapter for a long time but is mostly idle. The
 * adapter's light blinks from its hello until it is told that all is done, and
 * it blinks in just the same way after an error. A program that dies while the
 * adapter rests leaves no mess behind either. Wake it before using it again. */
void zb_adapter_rest(zb_adapter *adapter);
zb_result zb_adapter_wake(zb_adapter *adapter);

/* These return a count or value (0 or more), or a negative zb_result. After a
 * negative result the adapter must be recovered before anything else. */
int zb_bus_write(zb_adapter *adapter, bool attention, bool talk, const uint8_t *data, int length, int timeout_ms);
int zb_bus_read(zb_adapter *adapter, uint8_t *data, int length, int timeout_ms);
int zb_bus_was_last(zb_adapter *adapter);      /* did the talker say that was its last byte? */
int zb_bus_poll(zb_adapter *adapter);
int zb_bus_wait(zb_adapter *adapter, int wire, bool pulled, int timeout_ms);
int zb_bus_set_release(zb_adapter *adapter, int set, int release);
int zb_fast_write(zb_adapter *adapter, const uint8_t *data, int length, int timeout_ms);
int zb_fast_read(zb_adapter *adapter, uint8_t *data, int length, int timeout_ms);

const char *zb_result_text(zb_result result);
#endif
