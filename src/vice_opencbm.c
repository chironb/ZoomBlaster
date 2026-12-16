/* ZoomBlaster for VICE: a stand-in for OpenCBM's opencbm.dll.
 *
 * The emulator VICE loads a file of that name to use real disk drives. This one
 * has the 13 functions that VICE 3.10 asks for, and does the work with
 * ZoomBlaster's own code. It is not a replacement for other OpenCBM programs.
 *
 * VICE hands over one byte at a time. Bytes for the drive are collected here.
 * Bytes from the drive are not, unless ZB_VICE_READ_AHEAD says how many to ask
 * for at once: with VICE 3.10 and a real 1541, groups of 64 took 3.4 ms per byte
 * and single bytes 2.4. While VICE works through a group, the drive waits.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "drive.h"
#include "log.h"
#include "system.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#define CALL __cdecl
#else
#define EXPORT
#define CALL
#endif
typedef void *CBM_FILE;

enum { BUS_LISTEN = 0x20, BUS_TALK = 0x40, BUS_CHANNEL = 0x60, BUS_CLOSE = 0xe0, BUS_OPEN = 0xf0, UNLISTEN = 0x3f, UNTALK = 0x5f };
enum { BLOCK = 254, READ_AHEAD_AFTER = 32, READ_AHEAD = 254, START_UP_MS = 3000 };

/* Bytes that came from the drive but were not asked for yet. They belong to
 * one channel, and stay good if the program looks away in between. */
typedef struct ahead { int device, channel, position, length; bool ends; uint8_t data[READ_AHEAD]; } ahead;

static struct {
    zb_adapter adapter;
    zb_drive drive;                     /* only lends its functions; the device number changes */
    bool is_open;
    uint64_t reset_at;                  /* a drive needs a moment after that */
    /* sending */
    bool listening, naming;             /* naming: what is sent now is a file name */
    int device, channel, waiting;
    uint8_t buffer[BLOCK];
    size_t sent[16];                    /* per channel since it was opened: where in a block are we? */
    /* receiving */
    bool talking, talk_sent, last_had_end;
    int run;                            /* bytes asked for in a row */
    int group;                          /* how many to ask for at once */
    ahead ahead;
} v;

static uint64_t now(void) { return v.adapter.transport->now_ms(v.adapter.transport); }

static void save_log(void)
{
    char name[600];
    const char *folder = getenv("ZB_VICE_LOG_FOLDER");
    if (!folder) folder = getenv("TEMP");
    if (!folder) return;
    snprintf(name, sizeof name, "%s/zoomblaster-vice.log", folder);
    zb_log_save(name);
}

/* After trouble: get everything moving again, so that VICE can go on. */
static void mend(const char *what)
{
    if (!v.adapter.needs_recovery) return;
    zb_log("JAM: %s", what);
    zb_adapter_recover(&v.adapter, what);
    v.reset_at = now();
    v.listening = v.talking = false; v.waiting = 0; v.ahead.length = v.ahead.position = 0;
    save_log();
}

/* Calls a device. 1: it answered, 0: nobody there. Just after a reset, a drive
 * gets some time to start up. */
static int call_device(int direction, int device, int secondary)
{
    uint8_t message[2] = { (uint8_t)(direction | device), (uint8_t)secondary };
    if (zb_adapter_wake(&v.adapter) != ZB_OK) { mend("the adapter did not wake up"); if (v.adapter.needs_recovery) return 0; }
    for (;;) {
        int accepted = zb_bus_write(&v.adapter, true, direction == BUS_TALK, message, 2, ZB_PATIENCE_DISK_MS);
        if (accepted < 0) { mend("a drive did not answer its call"); return 0; }
        if (accepted == 2) {
            int lines;
            /* On IEEE-488, the adapter claims success even if nobody is there.
             * After "close" it lets the drive go by itself, so do not look. */
            if (!v.adapter.is_ieee488 || direction == BUS_TALK || (secondary & 0xf0) == BUS_CLOSE) return 1;
            lines = zb_bus_poll(&v.adapter);
            if (lines < 0) { mend("the adapter did not answer"); return 0; }
            if (lines & (ZB_LINE_NDAC | ZB_LINE_NRFD)) { v.adapter.transport->sleep_ms(v.adapter.transport, ZB_SETTLE_MS); return 1; }
        }
        if (!v.reset_at || now() - v.reset_at > START_UP_MS) { zb_adapter_rest(&v.adapter); return 0; }
        v.adapter.transport->sleep_ms(v.adapter.transport, 100);
    }
}

static bool send_bytes(const uint8_t *data, int length)
{
    int accepted = zb_bus_write(&v.adapter, false, false, data, length, ZB_PATIENCE_DISK_MS);
    if (accepted < 0) { mend("a drive stopped taking data"); return false; }
    return accepted == length;
}

/* Sends what has been collected. An IEEE-488 drive needs a pause at the start
 * of each block of a file; see send_ieee_block in file_writer.c. */
static bool flush(void)
{
    int at = 0, length = v.waiting;
    size_t *sent = &v.sent[v.channel & 15];
    v.waiting = 0;
    while (at < length && v.listening) {
        int part = length - at, in_block = (int)(*sent % BLOCK);
        bool pause = v.adapter.is_ieee488 && !v.naming && v.channel != 15 && in_block < 2;
        if (pause) part = 1;
        else if (part > BLOCK - in_block) part = BLOCK - in_block;
        if (!send_bytes(v.buffer + at, part)) { v.listening = false; return false; }
        if (pause) {
            zb_result result = zb_drive_let_settle(&v.drive);
            if (result != ZB_OK) { mend("a drive stayed busy"); v.listening = false; return false; }
        }
        at += part;
        if (!v.naming) *sent += (size_t)part;
    }
    return at == length;
}

static int say_goodbye(uint8_t goodbye)
{
    int accepted = zb_bus_write(&v.adapter, true, false, &goodbye, 1, ZB_PATIENCE_DISK_MS);
    if (accepted < 0) mend("a drive did not let go");
    zb_adapter_rest(&v.adapter);
    return accepted == 1 ? 0 : 1;
}

/* VICE does not always say when a drive may stop talking. */
static void end_talk(void)
{
    if (v.talking && v.talk_sent) say_goodbye(UNTALK);
    v.talking = v.talk_sent = false;
}

static int start_listening(unsigned char device, int secondary, bool naming)
{
    if (!v.is_open) return 1;
    end_talk(); v.waiting = 0;
    v.device = device; v.channel = secondary & 15; v.naming = naming;
    v.listening = call_device(BUS_LISTEN, device, secondary) == 1;
    return !v.listening;
}

static void forget_ahead(int device, int channel)
{
    if (v.ahead.device == device && (channel < 0 || v.ahead.channel == channel)) {
        if (v.ahead.position < v.ahead.length) zb_log("%d unread bytes of channel %d are out of date", v.ahead.length - v.ahead.position, v.ahead.channel);
        v.ahead.position = v.ahead.length = 0;
    }
}

/* ---- what VICE calls ---- */
EXPORT const char *CALL cbm_get_driver_name(int port) { (void)port; return "ZoomBlaster " ZOOMBLASTER_VERSION; }

EXPORT int CALL cbm_driver_open(CBM_FILE *file, int port)
{
    zb_result result;
    if (v.is_open) { *file = &v; return 0; }
    memset(&v, 0, sizeof v);
    *file = NULL;
    zb_log_start(false);
    zb_log("ZoomBlaster %s for VICE", ZOOMBLASTER_VERSION);
    zb_system_stay_awake();
    result = zb_adapter_open(&v.adapter, port);
    if (result != ZB_OK) {
        zb_log("cannot use the ZoomFloppy: %s", zb_result_text(result));
        save_log(); zb_log_end();
        return 1;
    }
    zb_drive_init(&v.drive, &v.adapter, 8, 0);
    v.group = getenv("ZB_VICE_READ_AHEAD") ? atoi(getenv("ZB_VICE_READ_AHEAD")) : 1;
    if (v.group < 1 || v.group > READ_AHEAD) v.group = 1;
    zb_adapter_rest(&v.adapter);
    v.is_open = true;
    *file = &v;
    return 0;
}

EXPORT void CALL cbm_driver_close(CBM_FILE file)
{
    (void)file;
    if (!v.is_open) return;
    if (v.listening) { flush(); if (v.listening) say_goodbye(UNLISTEN); }
    if (v.talking && v.talk_sent) say_goodbye(UNTALK);
    zb_adapter_close(&v.adapter);
    v.is_open = false;
    save_log();
    zb_log_end();
}

EXPORT int CALL cbm_reset(CBM_FILE file)
{
    (void)file;
    if (!v.is_open) return 1;
    v.listening = v.talking = false; v.waiting = 0; v.ahead.position = v.ahead.length = 0;
    memset(v.sent, 0, sizeof v.sent);
    if (zb_adapter_wake(&v.adapter) != ZB_OK || zb_adapter_reset_drives(&v.adapter) != ZB_OK) mend("the reset did not finish");
    zb_adapter_rest(&v.adapter);
    v.reset_at = now();
    return 0;
}

EXPORT int CALL cbm_listen(CBM_FILE file, unsigned char device, unsigned char channel)
{ (void)file; return start_listening(device, BUS_CHANNEL | (channel & 15), false); }

EXPORT int CALL cbm_open(CBM_FILE file, unsigned char device, unsigned char channel, const void *name, size_t length)
{
    int result;
    (void)file;
    forget_ahead(device, channel & 15);
    v.sent[channel & 15] = 0;
    result = start_listening(device, BUS_OPEN | (channel & 15), true);
    if (!result && name && length && !send_bytes(name, (int)length)) result = 1;
    return result;
}

EXPORT int CALL cbm_close(CBM_FILE file, unsigned char device, unsigned char channel)
{
    int result;
    (void)file;
    if (!v.is_open) return 1;
    forget_ahead(device, channel & 15);
    v.sent[channel & 15] = 0;
    end_talk(); v.waiting = 0; v.listening = false;
    if (call_device(BUS_LISTEN, device, BUS_CLOSE | (channel & 15)) != 1) return 1;
    result = say_goodbye(UNLISTEN);
    save_log();                         /* so that it can be read while VICE runs */
    return result;
}

EXPORT int CALL cbm_raw_write(CBM_FILE file, const void *data, size_t length)
{
    const uint8_t *bytes = data;
    (void)file;
    /* VICE looks for a missing drive here, not when it calls the drive. */
    if (!v.is_open || !v.listening) return 0;
    for (size_t i = 0; i < length; i++) {
        /* A command may move the place where a channel reads. */
        if (v.channel == 15 && !v.naming && v.waiting == 0 && bytes[i] != 'M') forget_ahead(v.device, -1);
        /* The last byte before UNLISTEN has to be marked as the last one. So
         * send a full buffer only when it is clear that more follows. */
        if (v.waiting == BLOCK && !flush()) return (int)i;
        v.buffer[v.waiting++] = bytes[i];
    }
    return (int)length;
}

EXPORT int CALL cbm_unlisten(CBM_FILE file)
{
    bool was_listening = v.listening, good;
    (void)file;
    if (!v.is_open) return 1;
    good = flush();
    if (v.listening || was_listening) good = !say_goodbye(UNLISTEN) && good;
    v.listening = false;
    return !good;
}

/* Bytes may be waiting here already; then the drive is only called later. */
EXPORT int CALL cbm_talk(CBM_FILE file, unsigned char device, unsigned char channel)
{
    (void)file;
    if (!v.is_open) return 1;
    end_talk(); v.listening = false; v.waiting = 0;
    v.device = device; v.channel = channel & 15; v.run = 0;
    v.talking = true; v.talk_sent = v.last_had_end = false;
    if (v.ahead.device != device || v.ahead.channel != v.channel || v.ahead.position >= v.ahead.length) {
        v.talk_sent = call_device(BUS_TALK, device, BUS_CHANNEL | v.channel) == 1;
        v.talking = v.talk_sent;
        return !v.talking;
    }
    return 0;
}

/* Reads from the drive. The firmware gives up after a second. A serial drive
 * that still holds the clock wire is only busy, so then ask again. */
static int fetch(uint8_t *data, int length)
{
    uint64_t give_up = now() + ZB_PATIENCE_DISK_MS;
    for (;;) {
        int got = zb_bus_read(&v.adapter, data, length, ZB_PATIENCE_DISK_MS), lines;
        if (got < 0) { mend("a drive stopped sending"); return 0; }
        if (got > 0 || v.adapter.is_ieee488 || now() >= give_up) return got;
        lines = zb_bus_was_last(&v.adapter);
        if (lines != 0) { if (lines < 0) mend("the adapter did not answer"); return 0; }
        lines = zb_bus_poll(&v.adapter);
        if (lines < 0) { mend("the adapter did not answer"); return 0; }
        if (!(lines & ZB_WIRE_CLOCK)) return 0;
    }
}

static bool read_byte(uint8_t *byte)
{
    ahead *a = &v.ahead;
    v.last_had_end = false;
    if (a->device == v.device && a->channel == v.channel && a->position < a->length) {
        *byte = a->data[a->position++];
        v.last_had_end = a->ends && a->position == a->length;
        return true;
    }
    if (!v.talk_sent) {
        v.talk_sent = call_device(BUS_TALK, v.device, BUS_CHANNEL | v.channel) == 1;
        if (!v.talk_sent) return false;
    }
    /* Programs that read only a few bytes get exactly those. Whoever keeps
     * reading, gets more at once. Never for the status channel, and not while
     * another channel still has bytes waiting here. */
    if (v.channel == 15 || a->position < a->length) {
        int last;
        if (fetch(byte, 1) != 1) return false;
        last = zb_bus_was_last(&v.adapter);
        if (last < 0) { mend("the adapter did not answer"); return false; }
        v.last_had_end = last;
        return true;
    }
    a->device = v.device; a->channel = v.channel;
    if (v.group > 1 && v.run >= READ_AHEAD_AFTER) zb_log("asking for %d bytes", v.group);
    a->length = fetch(a->data, v.run >= READ_AHEAD_AFTER ? v.group : 1);
    a->position = 0; a->ends = false;
    if (a->length <= 0) { a->length = 0; return false; }
    {
        int last = zb_bus_was_last(&v.adapter);
        if (last < 0) { mend("the adapter did not answer"); return false; }
        a->ends = last;
    }
    *byte = a->data[a->position++];
    v.last_had_end = a->ends && a->position == a->length;
    return true;
}

EXPORT int CALL cbm_raw_read(CBM_FILE file, void *data, size_t length)
{
    uint8_t *bytes = data;
    size_t got = 0;
    (void)file;
    if (length) bytes[0] = 0;
    if (!v.is_open || !v.talking) { v.last_had_end = false; return 0; }
    while (got < length && read_byte(bytes + got)) { got++; v.run++; if (v.last_had_end) break; }
    return (int)got;
}

EXPORT int CALL cbm_get_eoi(CBM_FILE file) { (void)file; return v.last_had_end; }

EXPORT int CALL cbm_untalk(CBM_FILE file)
{
    int result = 0;
    (void)file;
    if (!v.is_open) return 1;
    if (v.talking && v.talk_sent) result = say_goodbye(UNTALK);
    v.talking = v.talk_sent = false;
    return result;
}
