/* ZoomBlaster: reading a whole disk, and carrying on when the drive jams.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "disk_reader.h"
#include "drivecode_1541.h"
#include "log.h"
#include <stdio.h>
#include <string.h>

enum { MAX_JAMS_PER_SECTOR = 2, MAX_JAMS_IN_A_ROW = 4, MAX_NO_SHOWS = 2, DRIVE_RESTART_MS = 15000 };
enum { DATA_CHANNEL = 2, CODE_ID_MISMATCH = 11, CODE_NO_SYNC = 3, DEAD_TRACK_PROBES = 3 };

static void notice(zb_disk_reader *r, const char *text) { zb_log("%s", text); if (r->on_notice) r->on_notice(r, text); }

/* ---- fast reading: a small program running inside the 1541 ----
 * The program is OpenCBM's: "turboread1541" by Joe Forster/STA reads the
 * sector, "s1" by Michael Klein sends it. */
static zb_result fast_start(zb_disk_reader *r)
{
    zb_adapter *adapter = r->drive->adapter;
    zb_result result;
    int answer;
    zb_log("starting the fast reader in the drive");
    result = zb_drive_write_memory(r->drive, 0x0500, drivecode_turboread1541, sizeof drivecode_turboread1541);
    if (result == ZB_OK) result = zb_drive_write_memory(r->drive, 0x0700, drivecode_s1, sizeof drivecode_s1);
    if (result == ZB_OK) result = zb_drive_command(r->drive, "U4:", -1);
    if (result != ZB_OK) return result;
    r->fast_running = true;
    answer = zb_bus_wait(adapter, ZB_WIRE_DATA, true, ZB_PATIENCE_SHORT_MS);
    return answer < 0 ? (zb_result)answer : ZB_OK;
}

/* Returns an error map value, or a negative zb_result. */
static int fast_read_sector(zb_disk_reader *r, int track, int sector, uint8_t *data)
{
    uint8_t where[2] = { (uint8_t)track, (uint8_t)sector }, reply[257];
    int got = zb_fast_write(r->drive->adapter, where, 2, ZB_PATIENCE_SHORT_MS);
    if (got < 0) return got;
    got = zb_fast_read(r->drive->adapter, reply, sizeof reply, ZB_PATIENCE_DISK_MS);
    if (got < 0) return got;
    if (got != sizeof reply) { r->drive->adapter->needs_recovery = true; return ZB_DRIVE_SILENT; }
    if (reply[0] > ZB_SECTOR_OK) return reply[0];
    memcpy(data, reply + 1, 256);
    return ZB_SECTOR_OK;
}

/* Track 0 tells the program to finish. The very last bit is sent by hand,
 * because the drive stops answering right after it. */
static zb_result fast_stop(zb_disk_reader *r)
{
    zb_adapter *adapter = r->drive->adapter;
    uint8_t zero = 0;
    int result;
    if (!r->fast_running) return ZB_OK;
    r->fast_running = false;
    result = zb_fast_write(adapter, &zero, 1, ZB_PATIENCE_SHORT_MS);
    for (int bit = 7; result >= 0 && bit >= 0; bit--) {
        result = zb_bus_set_release(adapter, 0, ZB_WIRE_DATA | ZB_WIRE_CLOCK);
        if (result >= 0) result = zb_bus_wait(adapter, ZB_WIRE_CLOCK, true, ZB_PATIENCE_SHORT_MS);
        if (result >= 0) result = zb_bus_set_release(adapter, ZB_WIRE_DATA, 0);
        if (result >= 0) result = zb_bus_wait(adapter, ZB_WIRE_CLOCK, false, ZB_PATIENCE_SHORT_MS);
        if (result >= 0) result = zb_bus_set_release(adapter, ZB_WIRE_CLOCK, ZB_WIRE_DATA);
        if (result >= 0 && bit > 0) result = zb_bus_wait(adapter, ZB_WIRE_DATA, true, ZB_PATIENCE_SHORT_MS);
    }
    zb_log("fast reader finished: %s", result < 0 ? zb_result_text((zb_result)result) : "OK");
    return result < 0 ? (zb_result)result : ZB_OK;
}

/* ---- standard reading: plain DOS commands, works on every drive ---- */
static int standard_read_sector(zb_disk_reader *r, int track, int sector, uint8_t *data)
{
    char command[32];
    zb_result result;
    int status;
    snprintf(command, sizeof command, "U1:%d %d %d %d", DATA_CHANNEL, r->drive->unit, track, sector);
    result = zb_drive_command(r->drive, command, -1);
    if (result != ZB_OK) return result;
    status = zb_drive_status(r->drive, ZB_PATIENCE_DISK_MS);
    if (status < 0) return status;
    if (status >= 20) { zb_log("%d/%d: %s", track, sector, r->drive->status_text); return zb_error_code_from_dos(status); }
    snprintf(command, sizeof command, "B-P:%d 0", DATA_CHANNEL);
    result = zb_drive_command(r->drive, command, -1);
    if (result == ZB_OK) result = zb_drive_read_channel(r->drive, DATA_CHANNEL, data, 256);
    return result == ZB_OK ? ZB_SECTOR_OK : (int)result;
}

/* ---- keeping going ---- */
static zb_result prepare_drive(zb_disk_reader *r, bool fast, bool first_time)
{
    char command[8];
    zb_result result;
    int status;
    if (!strcmp(r->format->extension, "d71")) {
        result = zb_drive_command(r->drive, "U0>M1", -1);       /* 1571: use both sides */
        if (result != ZB_OK) return result;
    }
    snprintf(command, sizeof command, "I%d", r->drive->unit);
    result = zb_drive_command(r->drive, command, -1);
    if (result != ZB_OK) return result;
    status = zb_drive_status(r->drive, ZB_PATIENCE_DISK_MS);
    if (status < 0) return (zb_result)status;
    zb_log("initialize: %s", r->drive->status_text);
    if (status >= 20 && first_time) {
        if (status == 21 || status == 74) return ZB_DRIVE_ERROR;
        notice(r, "The directory track has a problem. Trying to read the disk anyway.");
    }
    if (fast) return fast_start(r);
    result = zb_drive_open(r->drive, DATA_CHANNEL, "#");
    if (result != ZB_OK) return result;
    status = zb_drive_status(r->drive, ZB_PATIENCE_SHORT_MS);
    if (status < 0) return (zb_result)status;
    r->channel_open = status < 20;
    return r->channel_open ? ZB_OK : ZB_DRIVE_ERROR;
}

static bool is_jam(int result)
{ return result == ZB_TIMEOUT || result == ZB_STALLED || result == ZB_USB_ERROR || result == ZB_DRIVE_SILENT || result == ZB_STUCK; }

/* Something got stuck. Reset the bus, wait for the drive to start up again and
 * get ready to read. Gives up with ZB_STUCK if the drive comes back but keeps
 * jamming, and with ZB_DRIVE_SILENT if it does not even come back. */
static zb_result unstick(zb_disk_reader *r, bool fast)
{
    zb_result result;
    int no_shows = 0;
    do {
        r->jams++; r->fast_running = r->channel_open = false;
        if (++r->jams_in_a_row > MAX_JAMS_IN_A_ROW) return ZB_STUCK;
        notice(r, "The drive stopped answering. Resetting it and carrying on.");
        result = zb_adapter_recover(r->drive->adapter, "the drive stopped answering");
        if (result != ZB_OK) return result == ZB_STUCK ? ZB_DRIVE_SILENT : result;
        result = zb_drive_wait_until_ready(r->drive, DRIVE_RESTART_MS);
        if (is_jam(result) && ++no_shows >= MAX_NO_SHOWS) return ZB_DRIVE_SILENT;
        if (result == ZB_OK) result = prepare_drive(r, fast, false);
    } while (is_jam(result));
    return result;
}

/* Reads one sector, surviving jams. Sets codes[block]; returns ZB_OK unless
 * the whole job has to stop. */
static zb_result read_sector(zb_disk_reader *r, int track, int sector, bool *fast)
{
    int block = zb_format_block(r->format, track, sector);
    uint8_t data[256];
    for (int jams_here = 0;;) {
        zb_result result;
        int code = ZB_SECTOR_OK;
        if (zb_cancel_requested) return ZB_CANCELLED;
        /* The DOS looks at whichever sector header passes first. If that one
         * has a foreign disk ID, it blames the sector it was asked for, healthy
         * or not. Asking again at another moment tells the two apart. */
        for (int attempt = 0; attempt == 0 || (code == CODE_ID_MISMATCH && attempt < 4); attempt++) {
            if (attempt) r->drive->adapter->transport->sleep_ms(r->drive->adapter->transport, 35 * attempt);
            code = *fast ? fast_read_sector(r, track, sector, data) : standard_read_sector(r, track, sector, data);
        }
        if (code >= 0) {
            r->jams_in_a_row = 0;
            r->codes[block] = (uint8_t)code;
            if (code == ZB_SECTOR_OK) memcpy(r->data + 256 * (size_t)block, data, 256);
            return ZB_OK;
        }
        if (!is_jam(code)) return (zb_result)code;
        zb_log("JAM at track %d sector %d: %s", track, sector, zb_result_text((zb_result)code));
        result = unstick(r, *fast);
        if (result == ZB_STUCK && *fast) {
            notice(r, "Fast reading keeps getting stuck. Switching to standard speed.");
            *fast = false; r->jams_in_a_row = 0;
            result = unstick(r, false);
        }
        if (result != ZB_OK) return result;
        if (++jams_here >= MAX_JAMS_PER_SECTOR) { r->codes[block] = ZB_SECTOR_NOT_READY; return ZB_OK; }
    }
}

/* How many sectors to skip ahead, so the next one is just coming round when
 * the last one has been sent. A sector that is just missed costs a whole turn
 * of the disk. The serial drives' numbers were measured on the simulated 1541,
 * plus a little margin. IEEE-488 drives are tuned while reading; see below. */
enum { TURN_MS = 200, FIRST_GAP_MS = 104, LONGEST_GAP_MS = 185, GAP_TOO_SHORT_MS = 20, SMALLEST_GAP_MS = 40 };

static int interleave_for(const zb_disk_reader *r, bool fast, int sectors)
{
    if (fast) return 3;
    if (!r->drive->adapter->is_ieee488) return 10;
    return (r->gap_ms * sectors + TURN_MS - 1) / TURN_MS;
}

/* Compares a track's time with what it should have been. If sectors were
 * missed, the next track gets a gap that is one sector longer. A real SFD-1001
 * was found to need more than 96 ms. */
static void tune_gap(zb_disk_reader *r, int track, int sectors, int steps, uint64_t elapsed_ms)
{
    int average, expected = interleave_for(r, false, sectors) * TURN_MS / sectors;
    if (steps < 8) return;
    average = (int)(elapsed_ms / (uint64_t)steps);
    if (average <= expected + GAP_TOO_SHORT_MS || r->gap_ms == SMALLEST_GAP_MS) return;
    r->gap_ms = expected + TURN_MS / sectors + 1;
    /* Too slow to catch any sector in the same turn: then shorter is better. */
    if (r->gap_ms > LONGEST_GAP_MS) r->gap_ms = SMALLEST_GAP_MS;
    zb_log("TUNING: track %d took %d ms per sector instead of %d; new gap %d ms", track, average, expected, r->gap_ms);
}

/* "No sync" means the drive found nothing at all on the track. Each sector of
 * such a track costs about ten seconds, so after a few of them, and not one
 * good sector, the rest get the same verdict until the next go at the disk. */
static zb_result read_tracks(zb_disk_reader *r, bool *fast, bool only_bad)
{
    for (int track = 1; track <= r->format->tracks; track++) {
        int sectors = zb_format_sectors(r->format, track), first = zb_format_block(r->format, track, 0), sector = 0;
        bool visited[64] = { false };
        int no_sync = 0, others = 0, steps = 0, jams_before = r->jams;
        uint64_t first_done = 0, last_done = 0;
        int skip = interleave_for(r, *fast, sectors);
        for (int count = 0; count < sectors; count++, sector = (sector + skip) % sectors) {
            zb_result result;
            while (visited[sector]) sector = (sector + 1) % sectors;
            visited[sector] = true;
            if (only_bad && r->codes[first + sector] == ZB_SECTOR_OK) { others++; continue; }
            if (no_sync >= DEAD_TRACK_PROBES && !others) {
                if (no_sync++ == DEAD_TRACK_PROBES) zb_log("track %d: nothing found on it, skipping the rest", track);
                r->codes[first + sector] = CODE_NO_SYNC;
            } else {
                result = read_sector(r, track, sector, fast);
                if (result != ZB_OK) return result;
                if (r->codes[first + sector] == CODE_NO_SYNC) no_sync++; else others++;
                last_done = r->drive->adapter->transport->now_ms(r->drive->adapter->transport);
                if (count == 0) first_done = last_done; else steps++;
                if (r->codes[first + sector] != ZB_SECTOR_OK) steps = -1000;     /* says nothing about the gap */
            }
            if (r->on_sector) r->on_sector(r, track, sector, r->codes[first + sector]);
        }
        if (!*fast && !only_bad && r->jams == jams_before && r->drive->adapter->is_ieee488)
            tune_gap(r, track, sectors, steps, last_done - first_done);
    }
    return ZB_OK;
}

static bool any_bad(const zb_disk_reader *r)
{
    int blocks = zb_format_blocks(r->format);
    for (int i = 0; i < blocks; i++) if (r->codes[i] != ZB_SECTOR_OK) return true;
    return false;
}

zb_result zb_read_disk(zb_disk_reader *r)
{
    bool fast = r->allow_fast && r->drive->family == ZB_FAMILY_1541 && !r->drive->adapter->is_ieee488
                && !strcmp(r->format->extension, "d64");
    zb_result result;
    r->jams = r->jams_in_a_row = 0; r->fast_running = r->channel_open = false; r->used_fast = fast; r->gap_ms = FIRST_GAP_MS;
    memset(r->data, 0, 256 * (size_t)zb_format_blocks(r->format));
    memset(r->codes, ZB_SECTOR_UNREAD, (size_t)zb_format_blocks(r->format));

    result = prepare_drive(r, fast, true);
    if (is_jam(result)) { zb_log("JAM while getting ready: %s", zb_result_text(result)); result = unstick(r, fast); }
    if (result == ZB_STUCK && fast) { fast = false; r->jams_in_a_row = 0; result = unstick(r, false); }
    if (result == ZB_OK) result = read_tracks(r, &fast, false);

    /* Bad sectors get a second look at standard speed, where the drive's own
     * DOS does the trying. */
    for (int attempt = 0; result == ZB_OK && any_bad(r) && attempt < r->retries; attempt++) {
        if (attempt == 0) notice(r, "Having another go at the bad sectors.");
        if (fast || r->fast_running) {
            result = fast_stop(r);
            fast = false;
        }
        if (result == ZB_OK && r->channel_open) { result = zb_drive_close(r->drive, DATA_CHANNEL); r->channel_open = false; }
        if (result == ZB_OK) result = prepare_drive(r, false, false);
        if (is_jam(result)) { zb_log("JAM while getting ready: %s", zb_result_text(result)); result = unstick(r, false); }
        if (result == ZB_OK) result = read_tracks(r, &fast, true);
    }
    /* Leave the drive idle. Trouble here does not spoil what was read. */
    if (result == ZB_OK) {
        zb_result ending = r->fast_running ? fast_stop(r) : ZB_OK;
        if (ending == ZB_OK && r->channel_open) ending = zb_drive_close(r->drive, DATA_CHANNEL);
        if (ending != ZB_OK) { zb_log("tidying up: %s", zb_result_text(ending)); r->drive->adapter->needs_recovery = true; }
    } else if (r->fast_running) {
        r->drive->adapter->needs_recovery = true;        /* only a reset ends the drive's program now */
    }
    return result;
}
