/* ZoomBlaster: the ZoomFloppy adapter, and how to get it unstuck.
 *
 * The messages follow the xum1541 firmware by Nate Lawson and the OpenCBM
 * team, version 8. The firmware is used exactly as it is.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "adapter.h"
#include "log.h"
#include <string.h>

enum { REQUEST_INIT = 1, REQUEST_RESET = 2, REQUEST_SHUTDOWN = 3 };
enum { COMMAND_READ = 8, COMMAND_WRITE = 9, COMMAND_GET_EOI = 23, COMMAND_POLL = 27, COMMAND_WAIT = 28, COMMAND_SET_RELEASE = 29 };
enum { PROTOCOL_NORMAL = 0x10, PROTOCOL_FAST = 0x20, FLAG_TALK = 1, FLAG_ATTENTION = 2 };
enum { INFO_INTERRUPTED = 0x01, INFO_IEEE488 = 0x10, INFO_TAPE = 0x20 };
enum { REPLY_READY = 2 };

/* A reset takes the adapter up to 1.6 seconds, during which it says nothing. */
enum { INIT_TIMEOUT_MS = 5000, QUICK_TIMEOUT_MS = 2000 };

const char *zb_result_text(zb_result result)
{
    switch (result) {
    case ZB_OK: return "OK";
    case ZB_TIMEOUT: return "no answer in time";
    case ZB_STALLED: return "the adapter gave up on the command";
    case ZB_GONE: return "the ZoomFloppy disappeared from USB (unplugged, or it restarted)";
    case ZB_USB_ERROR: return "USB error";
    case ZB_CANCELLED: return "cancelled";
    case ZB_BUSY: return "another program is using the ZoomFloppy";
    case ZB_NOT_FOUND: return "no ZoomFloppy found";
    case ZB_NO_DRIVER: return "the ZoomFloppy is plugged in, but its Windows driver is not installed";
    case ZB_WRONG_ADAPTER: return "this ZoomFloppy has firmware ZoomBlaster does not know (it needs version 7 or 8)";
    case ZB_DRIVE_SILENT: return "the drive does not answer";
    case ZB_DRIVE_ERROR: return "the drive reported an error";
    case ZB_OUT_OF_MEMORY: return "out of memory";
    case ZB_FILE_ERROR: return "could not write the file";
    case ZB_STUCK: return "the ZoomFloppy is stuck and could not be freed";
    }
    return "unknown error";
}

static int failed(zb_adapter *adapter, const char *what, int result)
{
    zb_log("%s: %s", what, zb_result_text((zb_result)result));
    adapter->needs_recovery = true;
    return result;
}

static int send_command(zb_adapter *adapter, uint8_t command, uint8_t a, uint8_t b, uint8_t c)
{
    uint8_t message[4] = { command, a, b, c };
    int sent;
    if (adapter->needs_recovery) return ZB_STUCK;
    sent = adapter->transport->bulk_out(adapter->transport, message, 4, QUICK_TIMEOUT_MS);
    if (sent < 0) return failed(adapter, "sending a command", sent);
    return sent == 4 ? 0 : failed(adapter, "sending a command", ZB_USB_ERROR);
}

static int collect_reply(zb_adapter *adapter, int timeout_ms)
{
    uint8_t reply[3] = { 0 };
    int got = adapter->transport->bulk_in(adapter->transport, reply, 3, timeout_ms);
    if (got < 0) return failed(adapter, "waiting for the adapter", got);
    if (got != 3 || reply[0] != REPLY_READY) { zb_log_bytes("unexpected reply", reply, got); return failed(adapter, "reply", ZB_USB_ERROR); }
    return reply[1] | reply[2] << 8;
}

static int simple_command(zb_adapter *adapter, uint8_t command, uint8_t a, uint8_t b, int timeout_ms)
{
    int result = send_command(adapter, command, a, b, 0);
    return result < 0 ? result : collect_reply(adapter, timeout_ms);
}

/* After a hello that found an unfinished command: clear what is left of it.
 * Do not assume it worked. Ask something harmless and see. */
static bool pick_up_again(zb_adapter *adapter)
{
    adapter->transport->sleep_ms(adapter->transport, 20);
    if (adapter->transport->clear_stalls(adapter->transport) < 0) { zb_log("could not clear the USB stall"); return false; }
    adapter->needs_recovery = false;
    return simple_command(adapter, COMMAND_GET_EOI, 0, 0, QUICK_TIMEOUT_MS) >= 0;
}

zb_result zb_adapter_recover(zb_adapter *adapter, const char *reason)
{
    zb_transport *transport = adapter->transport;
    int cancel_was_requested = zb_cancel_requested;
    zb_result outcome = ZB_STUCK;

    zb_log("RECOVERY: %s", reason);
    adapter->recoveries++;
    zb_cancel_requested = 0;             /* this has to finish even after Ctrl+C */
    for (int attempt = 1; attempt <= 3; attempt++) {
        uint8_t info[8] = { 0 };
        /* "Hello" arrives over the control channel, which works even when the
         * adapter hangs. Seeing an unfinished command, it resets the drives
         * and drops what it was doing. */
        int got = transport->control_in(transport, REQUEST_INIT, info, sizeof info, INIT_TIMEOUT_MS);
        zb_log("recovery attempt %d: hello returned %d, state %02x", attempt, got, info[2]);
        if (got == ZB_GONE) { outcome = ZB_GONE; break; }
        if (got < 3) continue;
        if (pick_up_again(adapter)) { outcome = ZB_OK; break; }
    }
    adapter->needs_recovery = outcome != ZB_OK;
    if (cancel_was_requested) zb_cancel_requested = 1;
    zb_log("RECOVERY: %s", outcome == ZB_OK ? "the adapter answers again" : zb_result_text(outcome));
    return outcome;
}

static uint64_t log_clock(void *context) { zb_transport *transport = context; return transport->now_ms(transport); }

zb_result zb_adapter_open(zb_adapter *adapter, int adapter_number)
{
    uint8_t info[8] = { 0 };
    zb_result result = ZB_OK;
    int got;

    memset(adapter, 0, sizeof *adapter);
    adapter->transport = zb_transport_open(adapter_number, &result);
    if (!adapter->transport) { zb_log("opening the adapter: %s", zb_result_text(result)); return result; }
    zb_log_set_clock(log_clock, adapter->transport);
    got = adapter->transport->control_in(adapter->transport, REQUEST_INIT, info, sizeof info, INIT_TIMEOUT_MS);
    if (got < 3) {
        zb_log("the adapter did not say hello: %d", got);
        result = got == ZB_GONE ? ZB_GONE : ZB_STUCK;
    } else {
        adapter->firmware_version = info[0];
        adapter->is_ieee488 = info[2] & INFO_IEEE488;
        zb_log("ZoomFloppy firmware %d, capabilities %02x, state %02x, %s bus", info[0], info[1], info[2],
               adapter->is_ieee488 ? "IEEE-488" : "serial (IEC)");
        if (info[0] < 7 || info[0] > 8) result = ZB_WRONG_ADAPTER;
        else if (info[2] & INFO_INTERRUPTED) {
            adapter->was_interrupted = true;
            zb_log("an earlier program was cut off and left the adapter stuck; the hello has reset it");
            if (!pick_up_again(adapter)) result = zb_adapter_recover(adapter, "it is still stuck");
            adapter->recoveries = 0;
        }
    }
    if (result != ZB_OK) zb_adapter_close(adapter);
    return result;
}

void zb_adapter_close(zb_adapter *adapter)
{
    if (!adapter->transport) return;
    if (adapter->needs_recovery) zb_adapter_recover(adapter, "leaving the adapter clean for the next program");
    adapter->transport->control_out(adapter->transport, REQUEST_SHUTDOWN, QUICK_TIMEOUT_MS);
    zb_log("closed the adapter");
    zb_log_set_clock(NULL, NULL);
    adapter->transport->close(adapter->transport);
    adapter->transport = NULL;
}

zb_result zb_adapter_reset_drives(zb_adapter *adapter)
{
    int result;
    zb_log("resetting the drives");
    result = adapter->transport->control_out(adapter->transport, REQUEST_RESET, INIT_TIMEOUT_MS);
    if (result >= 0) return ZB_OK;
    return (zb_result)failed(adapter, "reset", result);
}

void zb_adapter_rest(zb_adapter *adapter)
{
    if (adapter->is_resting || adapter->needs_recovery) return;
    adapter->is_resting = adapter->transport->control_out(adapter->transport, REQUEST_SHUTDOWN, QUICK_TIMEOUT_MS) >= 0;
}

zb_result zb_adapter_wake(zb_adapter *adapter)
{
    uint8_t info[8] = { 0 };
    int got;
    if (!adapter->is_resting) return ZB_OK;
    adapter->is_resting = false;
    got = adapter->transport->control_in(adapter->transport, REQUEST_INIT, info, sizeof info, INIT_TIMEOUT_MS);
    if (got >= 3) return ZB_OK;
    return (zb_result)failed(adapter, "waking the adapter", got < 0 ? got : ZB_STALLED);
}

int zb_bus_write(zb_adapter *adapter, bool attention, bool talk, const uint8_t *data, int length, int timeout_ms)
{
    uint8_t mode = (uint8_t)(PROTOCOL_NORMAL | (attention ? FLAG_ATTENTION : 0) | (talk ? FLAG_TALK : 0));
    int result = send_command(adapter, COMMAND_WRITE, mode, (uint8_t)length, (uint8_t)(length >> 8));
    if (result < 0) return result;
    zb_log_bytes(attention ? "bus command" : "bus write", data, length);
    result = adapter->transport->bulk_out(adapter->transport, data, length, timeout_ms);
    if (result < 0) return failed(adapter, "bus write", result);
    result = collect_reply(adapter, timeout_ms);
    if (result >= 0 && result != length) zb_log("only %d of %d bytes were accepted", result, length);
    return result;
}

static int read_with(zb_adapter *adapter, uint8_t protocol, uint8_t *data, int length, int timeout_ms, const char *what)
{
    int result = send_command(adapter, COMMAND_READ, protocol, (uint8_t)length, (uint8_t)(length >> 8));
    if (result < 0) return result;
    result = adapter->transport->bulk_in(adapter->transport, data, length, timeout_ms);
    if (result < 0) return failed(adapter, what, result);
    zb_log_bytes(what, data, result);
    return result;
}

int zb_bus_read(zb_adapter *adapter, uint8_t *data, int length, int timeout_ms)
{ return read_with(adapter, PROTOCOL_NORMAL, data, length, timeout_ms, "bus read"); }

int zb_fast_read(zb_adapter *adapter, uint8_t *data, int length, int timeout_ms)
{ return read_with(adapter, PROTOCOL_FAST, data, length, timeout_ms, "fast read"); }

int zb_fast_write(zb_adapter *adapter, const uint8_t *data, int length, int timeout_ms)
{
    int result = send_command(adapter, COMMAND_WRITE, PROTOCOL_FAST, (uint8_t)length, (uint8_t)(length >> 8));
    if (result < 0) return result;
    zb_log_bytes("fast write", data, length);
    result = adapter->transport->bulk_out(adapter->transport, data, length, timeout_ms);
    return result < 0 ? failed(adapter, "fast write", result) : result;
}

int zb_bus_was_last(zb_adapter *adapter) { return simple_command(adapter, COMMAND_GET_EOI, 0, 0, QUICK_TIMEOUT_MS); }
int zb_bus_poll(zb_adapter *adapter) { return simple_command(adapter, COMMAND_POLL, 0, 0, QUICK_TIMEOUT_MS); }
int zb_bus_wait(zb_adapter *adapter, int wire, bool pulled, int timeout_ms) { return simple_command(adapter, COMMAND_WAIT, (uint8_t)wire, pulled, timeout_ms); }
int zb_bus_set_release(zb_adapter *adapter, int set, int release) { return simple_command(adapter, COMMAND_SET_RELEASE, (uint8_t)set, (uint8_t)release, QUICK_TIMEOUT_MS); }
