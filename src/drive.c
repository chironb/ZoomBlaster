/* ZoomBlaster: talking to one drive in its own language, Commodore DOS.
 * The table of ROM signatures comes from OpenCBM's detect.c.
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
    drive->adapter = adapter; drive->device = device; drive->unit = unit; drive->model = "unknown drive";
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
    for (int i = 0; i < length && i < 16; i++)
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

zb_result zb_drive_close(zb_drive *drive, int channel)
{
    zb_result result = address(drive, BUS_LISTEN, BUS_CLOSE | channel, ZB_PATIENCE_SHORT_MS);
    return result == ZB_OK ? release(drive, UNLISTEN) : result;
}

/* Reads up to `length` bytes; returns how many came. */
static int receive_from(zb_drive *drive, int channel, uint8_t *data, int length, int timeout_ms)
{
    zb_result result = address(drive, BUS_TALK, BUS_CHANNEL | channel, timeout_ms);
    int got;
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

int zb_drive_read_text(zb_drive *drive, int channel, uint8_t *data, int size)
{
    /* One TALK for all of it: the adapter's reads end early at the last byte. */
    zb_result result = address(drive, BUS_TALK, BUS_CHANNEL | channel, ZB_PATIENCE_DISK_MS);
    int total = 0;
    if (result != ZB_OK) return result;
    while (total < size) {
        int wanted = size - total < 256 ? size - total : 256, last;
        int got = zb_bus_read(drive->adapter, data + total, wanted, ZB_PATIENCE_DISK_MS);
        if (got < 0) return got;
        total += got;
        if (got < wanted) break;
        last = zb_bus_was_last(drive->adapter);
        if (last < 0) return last;
        if (last) break;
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

static int read_memory_word(zb_drive *drive, unsigned where)
{
    int low = zb_drive_read_memory_byte(drive, where), high;
    if (low < 0) return low;
    high = zb_drive_read_memory_byte(drive, where + 1);
    return high < 0 ? high : low | high << 8;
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
    bool present;
    *result = address(drive, BUS_LISTEN, BUS_CHANNEL | 15, ZB_PATIENCE_SHORT_MS);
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

zb_result zb_drive_identify(zb_drive *drive)
{
    static const struct { unsigned signature; zb_drive_family family; const char *model; } known[] = {
        { 0xaaaa, ZB_FAMILY_1541, "1540 or 1541" }, { 0xf00f, ZB_FAMILY_1541, "1541-II" },
        { 0xcd18, ZB_FAMILY_1541, "1541C" }, { 0x8085, ZB_FAMILY_1541, "1541 with JiffyDOS" },
        { 0x10ca, ZB_FAMILY_1541, "1541 with DolphinDOS" }, { 0x6f10, ZB_FAMILY_1541, "1541 with SpeedDOS" },
        { 0x2710, ZB_FAMILY_1541, "1541 with ProfessionalDOS" }, { 0xaeea, ZB_FAMILY_1541, "1541 with 64'er DOS" },
        { 0x180d, ZB_FAMILY_1541, "1541 with Turbo Access" }, { 0x094c, ZB_FAMILY_1541, "1541 with Prologic DOS" },
        { 0xfed7, ZB_FAMILY_157X, "1570" }, { 0x02ac, ZB_FAMILY_157X, "1571" }, { 0x01ba, ZB_FAMILY_1581, "1581" },
        { 0xfeb6, ZB_FAMILY_2031, "2031" }, { 0x20f0, ZB_FAMILY_2040, "2040 (DOS 1)" }, { 0x32f0, ZB_FAMILY_2040, "3040 (DOS 1)" },
        { 0xc320, ZB_FAMILY_4040, "4040" }, { 0x20f8, ZB_FAMILY_4040, "4040" }, { 0xf2e9, ZB_FAMILY_8050, "8050" },
        { 0xc866, ZB_FAMILY_8250, "SFD-1001, 8250 or 8050 (DOS 2.7)" }, { 0xc611, ZB_FAMILY_8250, "SFD-1001, 8250 or 8050 (DOS 2.7)" },
    };
    int signature = read_memory_word(drive, 0xff40);
    if (signature < 0) return (zb_result)signature;
    if (signature == 0xaaaa) {
        /* Only filler there. Plain 1541s have that, but so do the 8050, 8250
         * and SFD-1001, so look at the interrupt vector as well. */
        int vector = read_memory_word(drive, 0xfffe);
        if (vector < 0) return (zb_result)vector;
        if (vector != 0xfe67) signature = vector;
    }
    drive->rom_signature = (unsigned)signature;
    for (size_t i = 0; i < sizeof known / sizeof known[0]; i++)
        if (known[i].signature == drive->rom_signature) { drive->family = known[i].family; drive->model = known[i].model; }
    if (drive->rom_signature == 0x01ba && read_memory_word(drive, 0x8008) == 0x4446) drive->model = "CMD FD-2000 or FD-4000";
    if (drive->adapter->is_ieee488 && (drive->family == ZB_FAMILY_1541 || drive->family == ZB_FAMILY_157X || drive->family == ZB_FAMILY_1581)) {
        drive->family = ZB_FAMILY_UNKNOWN; drive->model = "unknown IEEE-488 drive";     /* those are serial drives */
    }
    zb_log("device %d: signature %04x, %s", drive->device, drive->rom_signature, drive->model);
    return drive->adapter->needs_recovery ? ZB_TIMEOUT : ZB_OK;
}
