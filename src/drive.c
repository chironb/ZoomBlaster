/* ZoomBlaster: talking to one drive in its own language, Commodore DOS.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "drive.h"
#include "log.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

enum { BUS_LISTEN = 0x20, BUS_TALK = 0x40, BUS_CHANNEL = 0x60, BUS_CLOSE = 0xe0, BUS_OPEN = 0xf0 };
static const uint8_t UNLISTEN = 0x3f, UNTALK = 0x5f;

void zb_drive_init(zb_drive *drive, zb_adapter *adapter, int device, int unit)
{
    memset(drive, 0, sizeof *drive);
    drive->adapter = adapter; drive->device = device; drive->unit = unit; strcpy(drive->model, "unknown drive");
}

static zb_result address(zb_drive *drive, int direction, int secondary, int timeout_ms)
{
    uint8_t message[2] = { (uint8_t)(direction | drive->device), (uint8_t)secondary };
    int accepted = zb_bus_write(drive->adapter, true, direction == BUS_TALK, message, 2, timeout_ms);
    if (accepted < 0) return (zb_result)accepted;
    return accepted == 2 ? ZB_OK : ZB_DRIVE_SILENT;
}

static zb_result release(zb_drive *drive, uint8_t goodbye)
{
    int accepted = zb_bus_write(drive->adapter, true, false, &goodbye, 1, ZB_PATIENCE_DISK_MS);
    if (accepted < 0) return (zb_result)accepted;
    return accepted == 1 ? ZB_OK : ZB_DRIVE_SILENT;
}

static void settle(zb_drive *drive, const uint8_t *data, int length)
{
    /* Plain commands never hold such a byte, so they need not wait. */
    if (!drive->adapter->is_ieee488) return;
    for (int i = 0; i < length; i++)
        if ((data[i] & 0x3f) == 0x3f) { drive->adapter->transport->sleep_ms(drive->adapter->transport, ZB_SETTLE_MS); return; }
}

static zb_result send_to(zb_drive *drive, int secondary, const uint8_t *data, int length)
{
    zb_result result = address(drive, BUS_LISTEN, secondary, ZB_PATIENCE_DISK_MS), farewell;
    if (result != ZB_OK) return result;
    if (length > 0) {
        int accepted;
        settle(drive, data, length);
        accepted = zb_bus_write(drive->adapter, false, false, data, length, ZB_PATIENCE_DISK_MS);
        if (accepted < 0) return (zb_result)accepted;
        if (accepted != length) result = ZB_DRIVE_SILENT;
    }
    farewell = release(drive, UNLISTEN);
    return result != ZB_OK ? result : farewell;
}

zb_result zb_drive_command(zb_drive *drive, const void *command, int length)
{
    return send_to(drive, BUS_CHANNEL | 15, command, length < 0 ? (int)strlen(command) : length);
}

int zb_drive_offer_block(zb_drive *drive, int channel, const uint8_t *data, int pause_ms)
{
    char command[16];
    int accepted;
    zb_result result;
    snprintf(command, sizeof command, "B-P:%d 0", channel);
    result = zb_drive_command(drive, command, -1);
    if (result == ZB_OK) result = address(drive, BUS_LISTEN, BUS_CHANNEL | channel, ZB_PATIENCE_DISK_MS);
    if (result != ZB_OK) return result;
    if (pause_ms) drive->adapter->transport->sleep_ms(drive->adapter->transport, pause_ms);
    accepted = zb_bus_write(drive->adapter, false, false, data, 256, ZB_PATIENCE_DISK_MS);
    if (accepted < 0) return accepted;
    result = release(drive, UNLISTEN);
    return result != ZB_OK ? (int)result : accepted == 256;
}

zb_result zb_drive_fill_buffer(zb_drive *drive, int channel, const uint8_t *data)
{
    for (int attempt = 1; attempt <= (drive->adapter->is_ieee488 ? 5 : 1); attempt++) {
        int taken = zb_drive_offer_block(drive, channel, data, drive->adapter->is_ieee488 ? ZB_SETTLE_MS * attempt : 0);
        if (taken < 0) return (zb_result)taken;
        if (taken) {
            if (attempt > 1) zb_log("AGAIN: first byte %02x, the drive took the data at try %d", data[0], attempt);
            return ZB_OK;
        }
        if (zb_cancel_now) return ZB_CANCELLED;
    }
    return ZB_DRIVE_SILENT;
}

zb_result zb_drive_start_sending(zb_drive *drive, int channel)
{
    zb_result result = address(drive, BUS_LISTEN, BUS_CHANNEL | channel, ZB_PATIENCE_DISK_MS);
    if (result == ZB_OK && drive->adapter->is_ieee488) drive->adapter->transport->sleep_ms(drive->adapter->transport, ZB_SETTLE_MS);
    return result;
}

zb_result zb_drive_send(zb_drive *drive, const uint8_t *data, int length)
{
    int accepted = zb_bus_write(drive->adapter, false, false, data, length, ZB_PATIENCE_DISK_MS);
    return accepted < 0 ? (zb_result)accepted : accepted == length ? ZB_OK : ZB_DRIVE_SILENT;
}

zb_result zb_drive_let_settle(zb_drive *drive)
{
    zb_transport *transport = drive->adapter->transport;
    uint64_t give_up = transport->now_ms(transport) + ZB_PATIENCE_DISK_MS;
    for (;;) {
        int lines = zb_bus_poll(drive->adapter);
        if (lines < 0) return (zb_result)lines;
        if (!(lines & ZB_LINE_NRFD)) break;             /* "not ready for data" */
        if (zb_cancel_now) return ZB_CANCELLED;
        if (transport->now_ms(transport) >= give_up) { drive->adapter->needs_recovery = true; return ZB_DRIVE_SILENT; }
        transport->sleep_ms(transport, 2);
    }
    transport->sleep_ms(transport, ZB_REST_MS);
    return ZB_OK;
}

zb_result zb_drive_end_sending(zb_drive *drive) { return release(drive, UNLISTEN); }

zb_result zb_drive_open(zb_drive *drive, int channel, const char *name)
{ return send_to(drive, BUS_OPEN | channel, (const uint8_t *)name, (int)strlen(name)); }

zb_result zb_drive_open_bytes(zb_drive *drive, int channel, const uint8_t *name, int length) { return send_to(drive, BUS_OPEN | channel, name, length); }

zb_result zb_drive_close(zb_drive *drive, int channel)
{
    zb_result result = address(drive, BUS_LISTEN, BUS_CLOSE | channel, ZB_PATIENCE_SHORT_MS);
    return result == ZB_OK ? release(drive, UNLISTEN) : result;
}

/* Reads up to `length` bytes; returns how many came. */
static int receive_from(zb_drive *drive, int channel, uint8_t *data, int length, int timeout_ms)
{
    zb_result result;
    int got;
    if (drive->stops_mid_answer) return zb_drive_read_text(drive, channel, data, length);
    result = address(drive, BUS_TALK, BUS_CHANNEL | channel, timeout_ms);
    if (result != ZB_OK) return result;
    got = zb_bus_read(drive->adapter, data, length, timeout_ms);
    if (got < 0) return got;
    result = release(drive, UNTALK);
    return result == ZB_OK ? got : (int)result;
}

int zb_drive_status(zb_drive *drive, int timeout_ms)
{
    zb_transport *transport = drive->adapter->transport;
    uint64_t give_up = transport->now_ms(transport) + (uint64_t)timeout_ms;
    drive->status_text[0] = 0;
    for (;;) {
        /* A busy IEEE-488 drive may answer with nothing, or with the end of an
         * older message, for a while. Then ask again. */
        int got = receive_from(drive, 15, (uint8_t *)drive->status_text, (int)sizeof drive->status_text - 1, timeout_ms);
        if (got < 0) return got;
        drive->status_text[got] = 0;
        while (got > 0 && (unsigned char)drive->status_text[got - 1] < 32) drive->status_text[--got] = 0;
        if (got >= 2 && isdigit((unsigned char)drive->status_text[0]) && isdigit((unsigned char)drive->status_text[1]))
            return atoi(drive->status_text);
        if (got) zb_log("that is not a status message");
        if (transport->now_ms(transport) >= give_up) return ZB_DRIVE_SILENT;
        if (zb_cancel_now) return ZB_CANCELLED;
        transport->sleep_ms(transport, 50);
        if (zb_on_wait) zb_on_wait();
    }
}

zb_result zb_drive_read_channel(zb_drive *drive, int channel, uint8_t *data, int length)
{
    int got = receive_from(drive, channel, data, length, ZB_PATIENCE_SHORT_MS);
    if (got < 0) return (zb_result)got;
    return got == length ? ZB_OK : ZB_DRIVE_SILENT;
}

/* The MSD's DOS on IEEE-488 now and then stops talking after a byte (see
 * drivecode/msdbus.inc). The ZoomFloppy has that byte, but the DOS thinks
 * it was not taken: asked again, it starts with the same byte. A read that
 * ends without the last-byte signal has already waited for the adapter's
 * timeout, far longer than the DOS ever needs for a byte, so it stopped:
 * TALK again and drop the repeated byte. */
enum { MAX_RESTARTS = 64 };
static zb_result restart_talking(zb_drive *drive, int channel, int *restarts)
{
    uint8_t repeated;
    int got;
    zb_result result;
    if (++*restarts > MAX_RESTARTS) return ZB_DRIVE_SILENT;
    zb_log("the drive stopped in the middle of its answer: asking again");
    result = release(drive, UNTALK);
    if (result == ZB_OK) result = address(drive, BUS_TALK, BUS_CHANNEL | channel, ZB_PATIENCE_DISK_MS);
    if (result != ZB_OK) return result;
    got = zb_bus_read(drive->adapter, &repeated, 1, ZB_PATIENCE_DISK_MS);
    return got < 0 ? (zb_result)got : got == 1 ? ZB_OK : ZB_DRIVE_SILENT;
}

int zb_drive_read_text(zb_drive *drive, int channel, uint8_t *data, int size)
{
    /* One TALK for all of it: the adapter's reads end early at the last byte. */
    zb_result result = address(drive, BUS_TALK, BUS_CHANNEL | channel, ZB_PATIENCE_DISK_MS);
    int total = 0, restarts = 0;
    if (result != ZB_OK) return result;
    while (total < size) {
        int wanted = size - total < 256 ? size - total : 256, last;
        int got = zb_bus_read(drive->adapter, data + total, wanted, ZB_PATIENCE_DISK_MS);
        if (got < 0) return got;
        total += got;
        if (got < wanted && !drive->stops_mid_answer) break;
        last = zb_bus_was_last(drive->adapter);
        if (last < 0) return last;
        if (last) break;
        if (got < wanted && (result = restart_talking(drive, channel, &restarts)) != ZB_OK) return result;
    }
    result = release(drive, UNTALK);
    return result == ZB_OK ? total : (int)result;
}

int zb_drive_read_memory_byte(zb_drive *drive, unsigned where)
{
    uint8_t command[6] = { 'M', '-', 'R', (uint8_t)where, (uint8_t)(where >> 8), 1 }, value = 0;
    zb_result result = zb_drive_command(drive, command, 6);
    int got;
    if (result != ZB_OK) return result;
    got = receive_from(drive, 15, &value, 1, ZB_PATIENCE_SHORT_MS);
    return got < 0 ? got : got == 1 ? value : ZB_DRIVE_SILENT;
}

/* The oldest DOS versions give one byte each time, however many are wanted.
 * Never 13 at once: the DOS takes a 13 at the end of a command for its CR,
 * drops it, and gives one byte and a CR instead. Never past the end of a
 * page either: the 1541's and 2031's DOS go back to the start of the page. */
zb_result zb_drive_read_memory(zb_drive *drive, unsigned where, uint8_t *data, int length)
{
    while (length > 0) {
        int size = drive->memory_byte_by_byte ? 1 : length < 64 ? length : 64, got;
        if (size > 256 - (int)(where & 255)) size = 256 - (int)(where & 255);
        if (size == '\r') size--;
        uint8_t command[6] = { 'M', '-', 'R', (uint8_t)where, (uint8_t)(where >> 8), (uint8_t)size };
        zb_result result = zb_drive_command(drive, command, 6);
        if (result != ZB_OK) return result;
        got = zb_drive_read_text(drive, 15, data, size);
        if (got < 0) return (zb_result)got;
        if (!got) return ZB_DRIVE_SILENT;
        /* The MSD's DOS on IEEE-488 now and then stops after a byte and
         * leaves the ZoomFloppy waiting (see drivecode/msdbus.inc). A single
         * byte comes through every time, so from now on ask for one at a time. */
        if (got < size && drive->adapter->is_ieee488) drive->memory_byte_by_byte = true;
        data += got; where += (unsigned)got; length -= got;
    }
    return ZB_OK;
}

zb_result zb_drive_write_memory(zb_drive *drive, unsigned where, const uint8_t *data, int length)
{
    while (length > 0) {
        uint8_t command[6 + 32] = { 'M', '-', 'W', (uint8_t)where, (uint8_t)(where >> 8), 0 };
        int size = length < 32 ? length : 32;
        zb_result result;
        command[5] = (uint8_t)size;
        memcpy(command + 6, data, (size_t)size);
        result = zb_drive_command(drive, command, 6 + size);
        if (result != ZB_OK) return result;
        data += size; where += (unsigned)size; length -= size;
    }
    return ZB_OK;
}

bool zb_drive_is_present(zb_drive *drive, zb_result *result)
{
    bool present, may_be_1581 = drive->family == ZB_FAMILY_UNKNOWN || drive->family == ZB_FAMILY_1581;
    *result = address(drive, BUS_LISTEN, BUS_CHANNEL | 15, may_be_1581 ? ZB_PATIENCE_START_MS : ZB_PATIENCE_SHORT_MS);
    if (*result == ZB_DRIVE_SILENT) { *result = ZB_OK; return false; }
    if (*result != ZB_OK) return false;
    present = true;
    if (drive->adapter->is_ieee488) {
        /* Here the adapter claims success even if nobody is there. A drive
         * that is listening holds one of the handshake lines, so look. */
        int lines = zb_bus_poll(drive->adapter);
        if (lines < 0) { *result = (zb_result)lines; return false; }
        present = lines & (ZB_LINE_NDAC | ZB_LINE_NRFD);
    }
    *result = release(drive, UNLISTEN);
    if (*result == ZB_DRIVE_SILENT) *result = ZB_OK;
    return present && *result == ZB_OK;
}

zb_result zb_drive_wait_until_ready(zb_drive *drive, int timeout_ms)
{
    zb_transport *transport = drive->adapter->transport;
    uint64_t give_up = transport->now_ms(transport) + (uint64_t)timeout_ms;
    zb_result result;
    for (;;) {
        if (zb_drive_is_present(drive, &result)) {
            int status = zb_drive_status(drive, ZB_PATIENCE_SHORT_MS);
            if (status >= 0) return ZB_OK;
            result = (zb_result)status;
        }
        if (result != ZB_OK && result != ZB_DRIVE_SILENT) return result;
        if (transport->now_ms(transport) >= give_up) return ZB_DRIVE_SILENT;
        transport->sleep_ms(transport, 200);
        if (zb_cancel_now) return ZB_CANCELLED;
    }
}

int zb_drive_is_write_protected(zb_drive *drive)
{
    int port;
    if (drive->family != ZB_FAMILY_1541 && drive->family != ZB_FAMILY_157X) return 0;
    port = zb_drive_read_memory_byte(drive, 0x1c00);         /* bit 4: light falls through the notch */
    if (port < 0) return port;
    return !(port & 0x10);
}
