/* ZoomBlaster test simulator: an IEEE-488 drive (8050, 8250 or SFD-1001).
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "drive_ieee.h"
#include <stdio.h>
#include <string.h>

static int sectors_on_track(int track) { track = (track - 1) % 77 + 1; return track < 40 ? 29 : track < 54 ? 27 : track < 65 ? 25 : 23; }

static void set_status(drive_ieee *d, int code, const char *text, int track, int sector)
{
    d->status_length = (size_t)snprintf((char *)d->status, sizeof d->status, "%02d,%s,%02d,%02d\r", code, text, track, sector);
    d->status_position = 0;
    d->status_is_memory = false;
}

void drive_ieee_power_on(drive_ieee *d)
{
    d->lines = 0; d->data = 0; d->listening = d->talking = d->frozen = d->secondary_expected = d->opening = false;
    d->command_length = d->open_length = 0; d->accept_state = d->talk_state = 0;
    d->busy_until_us = d->now_us + 900000;
    set_status(d, 73, "CBM DOS V2.7 8250", 0, 0);
}

static void read_block(drive_ieee *d, int drive, int track, int sector)
{
    int block = 0, error = 1;
    static const struct { int code; const char *text; } text[16] = {
        [2] = {20, "READ ERROR"}, [3] = {21, "READ ERROR"}, [4] = {22, "READ ERROR"}, [5] = {23, "READ ERROR"},
        [9] = {27, "READ ERROR"}, [11] = {29, "DISK ID MISMATCH"}, [15] = {74, "DRIVE NOT READY"} };
    if (d->freeze_at_block && ++d->blocks_read >= d->freeze_at_block) { d->frozen = true; d->freeze_at_block = 0; return; }
    if (track < 1 || track > 77 * d->sides || sector < 0 || sector >= sectors_on_track(track)) { set_status(d, 66, "ILLEGAL TRACK OR SECTOR", track, sector); return; }
    if (drive < 0 || drive >= d->drives || !d->image[drive]) { set_status(d, 74, "DRIVE NOT READY", 0, 0); return; }
    for (int t = 1; t < track; t++) block += sectors_on_track(t);
    block += sector;
    if (d->errors[drive]) error = d->errors[drive][block];
    if (error == 1) {
        /* A turn takes 200 ms; wait until the sector comes round and has passed. */
        uint64_t sector_us = 200000 / (uint64_t)sectors_on_track(track), ready = d->now_us + d->job_delay_us;
        if (track != d->last_track) ready += 30000;
        d->busy_until_us = ready + (200000 + (uint64_t)sector * sector_us - ready % 200000) % 200000 + sector_us;
        d->last_track = track;
    } else d->busy_until_us = d->now_us + 400000;
    if (error == 1 || error == 5) memcpy(d->buffer, d->image[drive] + 256 * (size_t)block, 256);
    d->buffer_position = 0;
    if (error == 1) set_status(d, 0, " OK", 0, 0);
    else set_status(d, text[error & 15].code, text[error & 15].text, track, sector);
}

static void run_command(drive_ieee *d)
{
    char *text = (char *)d->command;
    int a, b, c, e;
    d->command[d->command_length < 63 ? d->command_length : 63] = 0;
    while (d->command_length && text[d->command_length - 1] == '\r') text[--d->command_length] = 0;
    if (d->command_length >= 5 && !memcmp(text, "M-R", 3)) {
        uint16_t address = (uint16_t)(d->command[3] | d->command[4] << 8);
        int count = d->command_length > 5 ? d->command[5] : 1;
        d->status_length = (size_t)count;
        for (int i = 0; i < count && i < 64; i++) {
            uint16_t at = (uint16_t)(address + i);
            d->status[i] = at == 0xfffe ? (uint8_t)d->rom_magic : at == 0xffff ? (uint8_t)(d->rom_magic >> 8) : 0xaa;
        }
        d->status_position = 0; d->status_is_memory = true;
    } else if (sscanf(text, "U1:%d %d %d %d", &a, &b, &c, &e) == 4 || sscanf(text, "U1 %d %d %d %d", &a, &b, &c, &e) == 4) {
        read_block(d, b, c, e);
    } else if (sscanf(text, "B-P:%d %d", &a, &b) == 2 || sscanf(text, "B-P %d %d", &a, &b) == 2) {
        d->buffer_position = (size_t)(b & 255); set_status(d, 0, " OK", 0, 0);
    } else if (text[0] == 'I') {
        int drive = text[1] == '1';
        d->busy_until_us = d->now_us + 1000000;
        if (drive >= d->drives || !d->image[drive]) set_status(d, 74, "DRIVE NOT READY", 0, 0);
        else set_status(d, 0, " OK", 0, 0);
    } else if (!strncmp(text, "UJ", 2) || !strncmp(text, "UI", 2)) {
        drive_ieee_power_on(d);
    } else if (d->command_length) {
        set_status(d, 31, "SYNTAX ERROR", 0, 0);
    }
    d->command_length = 0;
}

static void finish_listening(drive_ieee *d)
{
    if (!d->listening) return;
    d->listening = false;
    if (d->opening) { d->opening = false; set_status(d, d->open_length && d->open_name[0] == '#' ? 0 : 33, d->open_length && d->open_name[0] == '#' ? " OK" : "SYNTAX ERROR", 0, 0); }
    else if (d->channel == 15 && d->command_length) run_command(d);
}

static void accept_byte(drive_ieee *d, uint8_t byte, bool attention)
{
    if (attention) {
        if (byte == 0x3f) { finish_listening(d); return; }
        if (byte == 0x5f) { d->talking = false; return; }
        if ((byte & 0xe0) == 0x20) { d->secondary_expected = d->listening = (byte & 31) == d->device_number; return; }
        if ((byte & 0xe0) == 0x40) { d->secondary_expected = d->talking = (byte & 31) == d->device_number; return; }
        if (!d->secondary_expected) return;
        d->secondary_expected = false;
        d->channel = byte & 15;
        d->opening = (byte & 0xf0) == 0xf0;
        if (d->opening) d->open_length = 0;
        if ((byte & 0xf0) == 0xe0) set_status(d, 0, " OK", 0, 0);
        return;
    }
    if (!d->listening) return;
    if (d->opening) { if (d->open_length < sizeof d->open_name) d->open_name[d->open_length++] = byte; }
    else if (d->channel == 15) { if (d->command_length < 60) d->command[d->command_length++] = byte; }
}

/* Next byte to send on the current channel; false if there is nothing to say. */
static bool next_byte(drive_ieee *d, uint8_t *byte, bool *last)
{
    if (d->channel == 15) {
        if (d->status_position >= d->status_length) set_status(d, 0, " OK", 0, 0);
        *byte = d->status[d->status_position];
        *last = d->status_position + 1 >= d->status_length;
        return true;
    }
    *byte = d->buffer[d->buffer_position];
    *last = d->buffer_position == 255;
    return true;
}

static void byte_taken(drive_ieee *d)
{
    if (d->channel == 15) { if (++d->status_position >= d->status_length) set_status(d, 0, " OK", 0, 0); }
    else d->buffer_position = (d->buffer_position + 1) & 255;
}

void drive_ieee_run(drive_ieee *d, uint64_t now, uint8_t host, uint8_t host_data)
{
    bool attention = host & IEEE_LINE_ATN;
    d->now_us = now; d->host_lines = host; d->host_data = host_data;
    if (host & IEEE_LINE_IFC) { if (d->frozen || d->busy_until_us < now) drive_ieee_power_on(d); d->lines = 0; return; }
    if (d->frozen) { d->lines = IEEE_LINE_NDAC | IEEE_LINE_NRFD; return; }
    if (now < d->next_step_us) return;
    if (attention || d->listening) {
        bool ready = now >= d->busy_until_us;
        d->talk_state = 0; d->data = 0;
        switch (d->accept_state) {
        case 0:
            d->lines = (uint8_t)(IEEE_LINE_NDAC | (ready ? 0 : IEEE_LINE_NRFD));
            if (ready && (host & IEEE_LINE_DAV)) { d->lines |= IEEE_LINE_NRFD; d->accept_state = 1; d->next_step_us = now + 30; }
            break;
        case 1:
            accept_byte(d, host_data, attention);
            d->lines = IEEE_LINE_NRFD; d->accept_state = 2;
            break;
        default:
            if (!(host & IEEE_LINE_DAV)) { d->lines = IEEE_LINE_NDAC | IEEE_LINE_NRFD; d->accept_state = 0; d->next_step_us = now + 20; }
            break;
        }
        return;
    }
    if (d->accept_state == 2 && (host & IEEE_LINE_DAV)) return;
    d->accept_state = 0;
    if (!d->talking) { d->lines = 0; d->data = 0; d->talk_state = 0; return; }
    switch (d->talk_state) {
    case 0: {
        uint8_t byte; bool last;
        d->lines = 0;
        if (now < d->busy_until_us || (host & IEEE_LINE_NRFD) || !(host & IEEE_LINE_NDAC)) return;
        next_byte(d, &byte, &last);
        d->data = byte; d->lines = last ? IEEE_LINE_EOI : 0;
        d->talk_state = 1; d->next_step_us = now + 10;
        break; }
    case 1: d->lines |= IEEE_LINE_DAV; d->talk_state = 2; break;
    case 2: if (!(host & IEEE_LINE_NDAC)) { d->lines = 0; d->data = 0; byte_taken(d); d->talk_state = 0; d->next_step_us = now + 60; } break;
    }
}
