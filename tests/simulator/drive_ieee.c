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
        [7] = {22, "READ ERROR"}, [9] = {27, "READ ERROR"}, [11] = {29, "DISK ID MISMATCH"}, [15] = {74, "DRIVE NOT READY"} };
    if (d->freeze_at_block && ++d->blocks_read >= d->freeze_at_block) { d->frozen = true; d->freeze_at_block = 0; return; }
    if (track < 1 || track > 77 * d->sides || sector < 0 || sector >= sectors_on_track(track)) { set_status(d, 66, "ILLEGAL TRACK OR SECTOR", track, sector); return; }
    if (drive < 0 || drive >= d->drives || !d->image[drive]) { set_status(d, 74, "DRIVE NOT READY", 0, 0); return; }
    for (int t = 1; t < track; t++) block += sectors_on_track(t);
    block += sector;
    if (d->errors[drive]) error = d->errors[drive][block];
    if (error == 14) error = 1;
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

/* U2: the sector is written when it comes round, and checked one turn later.
 * Map value 7 is a spot that cannot hold data; 14 one that fails silently. */
static void write_block(drive_ieee *d, int drive, int track, int sector)
{
    uint8_t written[256];
    int block = sector, error = 1;
    memcpy(written, d->buffer, 256);
    for (int t = 1; t < track && t <= 77 * d->sides; t++) block += sectors_on_track(t);
    if (drive >= 0 && drive < d->drives && d->errors[drive] && track >= 1 && track <= 77 * d->sides) error = d->errors[drive][block];
    read_block(d, drive, track, sector);
    memcpy(d->buffer, written, 256);
    if (d->frozen || memcmp(d->status, "66", 2) == 0 || memcmp(d->status, "74", 2) == 0) return;
    if (d->write_protected) { set_status(d, 26, "WRITE PROTECT ON", track, sector); return; }
    d->busy_until_us += 200000;
    if (error == 7) { set_status(d, 25, "WRITE ERROR", track, sector); return; }
    if (error == 2 || error == 3) return;                       /* no header to write behind */
    if (error != 14) memcpy(d->image[drive] + 256 * (size_t)block, written, 256);
    set_status(d, 0, " OK", 0, 0);
}

/* Like the real thing: a full format fills the disk and takes 2.5 minutes, a
 * quick one needs an ID that is already there and only renews the directory. */
static void format_disk(drive_ieee *d, int drive, char *name)
{
    char *comma = strchr(name, ',');
    uint8_t *header, id[2];
    size_t size = d->sides == 2 ? 1066496 : 533248, blocks = 0;
    if (drive >= d->drives || !d->image[drive]) { set_status(d, 74, "DRIVE NOT READY", 0, 0); return; }
    if (d->write_protected) { d->busy_until_us = d->now_us + 2000000; set_status(d, 26, "WRITE PROTECT ON", 0, 0); return; }
    if (!comma && d->blank) { d->busy_until_us = d->now_us + 3000000; set_status(d, 21, "READ ERROR", 39, 0); return; }
    for (int t = 1; t < 39; t++) blocks += (size_t)sectors_on_track(t);
    header = d->image[drive] + 256 * blocks;
    memcpy(id, comma ? (uint8_t *)comma + 1 : header + 24, 2);
    if (comma) { *comma = 0; memset(d->image[drive], 0, size); }
    memset(header, 0, 512);
    header[0] = 38; header[2] = 'C';
    memset(header + 6, 0xa0, 27); memcpy(header + 6, name, strlen(name) < 16 ? strlen(name) : 16);
    memcpy(header + 24, id, 2); header[27] = '2'; header[28] = 'C';
    header[256 + 1] = 0xff;
    d->blank = false;
    d->busy_until_us = d->now_us + (comma ? 150000000ull : 4000000ull);
    set_status(d, 0, " OK", 0, 0);
}

static void list_directory(drive_ieee *d, int drive)
{
    size_t blocks = 0, n;
    const uint8_t *header;
    uint8_t *out = d->listing;
    d->listing_length = 0; d->buffer_position = 0;
    d->busy_until_us = d->now_us + 300000;
    if (drive >= d->drives || !d->image[drive]) { set_status(d, 74, "DRIVE NOT READY", 0, 0); return; }
    if (d->blank) { d->busy_until_us = d->now_us + 3000000; set_status(d, 21, "READ ERROR", 39, 0); return; }
    for (int t = 1; t < 39; t++) blocks += (size_t)sectors_on_track(t);
    header = d->image[drive] + 256 * blocks;
    memcpy(out, "\x01\x04\x01\x01", 4); out[4] = (uint8_t)drive; out[5] = 0; out[6] = 0x12; out[7] = '"';
    for (int i = 0; i < 16; i++) out[8 + i] = header[6 + i] == 0xa0 ? ' ' : header[6 + i];
    out[24] = '"'; out[25] = ' '; memcpy(out + 26, header + 24, 5); out[28] = ' '; out[31] = 0;
    memcpy(out + 32, "\x01\x01\x25\x10", 4);                   /* 4133 */
    memcpy(out + 36, "BLOCKS FREE.             \0\0\0", 28); n = 64;
    d->listing_length = n;
    set_status(d, 0, " OK", 0, 0);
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
    } else if (sscanf(text, "U2:%d %d %d %d", &a, &b, &c, &e) == 4) {
        write_block(d, b, c, e);
    } else if (sscanf(text, "B-P:%d %d", &a, &b) == 2 || sscanf(text, "B-P %d %d", &a, &b) == 2) {
        d->buffer_position = (size_t)(b & 255); set_status(d, 0, " OK", 0, 0);
    } else if (text[0] == 'N' && strchr(text, ':')) {
        format_disk(d, text[1] == '1', strchr(text, ':') + 1);
    } else if (text[0] == 'I') {
        int drive = text[1] == '1';
        d->busy_until_us = d->now_us + 1000000;
        if (drive >= d->drives || !d->image[drive]) set_status(d, 74, "DRIVE NOT READY", 0, 0);
        else if (d->blank) set_status(d, 21, "READ ERROR", 39, 0);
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
    if (d->opening && d->open_length && d->open_name[0] == '$') { d->opening = false; list_directory(d, d->open_length > 1 && d->open_name[1] == '1'); }
    else if (d->opening) { d->opening = false; set_status(d, d->open_length && d->open_name[0] == '#' ? 0 : 33, d->open_length && d->open_name[0] == '#' ? " OK" : "SYNTAX ERROR", 0, 0); }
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
    if ((byte & 0x3f) == 0x3f && d->now_us < d->attention_ended_us + 3000) {
        d->dice = d->dice * 1103515245u + 12345u;
        if ((d->dice >> 16) % 100 < d->shaky_percent) {
            if (byte == 0x3f) { finish_listening(d); return; }      /* taken for UNLISTEN */
            if (byte == 0xbf) return;                               /* lost */
            byte &= 0xf8;                                           /* misread */
        }
    }
    if (d->opening) { if (d->open_length < sizeof d->open_name) d->open_name[d->open_length++] = byte; }
    else if (d->channel == 15) { if (d->command_length < 60) d->command[d->command_length++] = byte; }
    else if (d->channel == 2) { d->buffer[d->buffer_position] = byte; d->buffer_position = (d->buffer_position + 1) & 255; }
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
    if (d->channel == 0) {
        if (d->buffer_position >= d->listing_length) return false;
        *byte = d->listing[d->buffer_position]; *last = d->buffer_position + 1 >= d->listing_length;
        return true;
    }
    *byte = d->buffer[d->buffer_position];
    *last = d->buffer_position == 255;
    return true;
}

static void byte_taken(drive_ieee *d)
{
    if (d->channel == 15) { if (++d->status_position >= d->status_length) set_status(d, 0, " OK", 0, 0); }
    else if (d->channel == 0) d->buffer_position++;
    else d->buffer_position = (d->buffer_position + 1) & 255;
}

void drive_ieee_run(drive_ieee *d, uint64_t now, uint8_t host, uint8_t host_data)
{
    bool attention = host & IEEE_LINE_ATN;
    if (attention) d->attention_ended_us = now;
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
        if (!next_byte(d, &byte, &last)) return;
        d->data = byte; d->lines = last ? IEEE_LINE_EOI : 0;
        d->talk_state = 1; d->next_step_us = now + 10;
        break; }
    case 1: d->lines |= IEEE_LINE_DAV; d->talk_state = 2; break;
    case 2: if (!(host & IEEE_LINE_NDAC)) { d->lines = 0; d->data = 0; byte_taken(d); d->talk_state = 0; d->next_step_us = now + 60; } break;
    }
}
