/* ZoomBlaster test simulator: an IEEE-488 drive (8050, 8250 or SFD-1001).
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "drive_ieee.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The 8050's zones, or the 1541's on an MSD */
static int sectors_on_track(const drive_ieee *d, int track)
{
    if (d->msd) return track <= 17 ? 21 : track <= 24 ? 19 : track <= 30 ? 18 : 17;
    track = (track - 1) % 77 + 1;
    return track < 40 ? 29 : track < 54 ? 27 : track < 65 ? 25 : 23;
}
static int track_count(const drive_ieee *d) { return d->msd ? 35 : 77 * d->sides; }

static void set_status(drive_ieee *d, int code, const char *text, int track, int sector)
{
    d->status_length = (size_t)snprintf((char *)d->status, sizeof d->status, "%02d,%s,%02d,%02d\r", code, text, track, sector);
    d->status_position = 0;
    d->status_is_memory = false;
}

void drive_ieee_power_on(drive_ieee *d)
{
    d->lines = 0; d->data = 0; d->listening = d->talking = d->frozen = d->secondary_expected = d->opening = false;
    d->entry = NULL; d->file_channel = d->reading_channel = -1;
    d->command_length = d->open_length = 0; d->accept_state = d->talk_state = 0;
    d->busy_until_us = d->now_us + 900000; d->job_done_us = 0;
    d->touched_bus = d->live_pending = d->live = false; d->controller_slot = -1; d->controller_track[0] = d->controller_track[1] = 1;
    memset(d->memory, 0, 0xc000);
    for (int i = 0; i < 0x400; i++) d->memory[0x1000 + i] = 0xaa;
    d->memory[0x1003] = 1; d->memory[0x10ac] = (uint8_t)d->sides; d->memory[0x10ea] = 1; d->memory[0x43a4] = d->sides == 2 ? 0 : 0xff;
    set_status(d, 73, d->rom_magic == 0xf2e9 ? "CBM DOS V2.5 8050" : "CBM DOS V2.7 8250", 0, 0);
    if (d->msd) {
        set_status(d, 73, "M.S.D. DOS V2.3", 0, 0);
        d->memory[0xb7] = d->drives == 2;
        d->memory[0] = 0xfd; d->memory[1] = 0xff; d->memory[2] = 0x33; d->memory[3] = 0x55;
        d->msd_irq_at_us = 0;
    }
}

/* ---- memory, and programs running in it ---- */
static uint32_t crc_bytes(uint32_t crc, const uint8_t *data, size_t size)
{
    while (size--) { crc ^= *data++; for (int i = 0; i < 8; i++) crc = crc >> 1 ^ (crc & 1 ? 0xedb88320u : 0); }
    return crc;
}

/* Changes the four bytes at `at` so that the whole has the wanted checksum. The
 * real ROMs belong to Commodore, so the simulator makes do with look-alikes. */
static void give_checksum(uint8_t *data, size_t size, size_t at, uint32_t wanted)
{
    uint32_t state = ~wanted, before = crc_bytes(0xffffffffu, data, at);
    for (size_t i = size; i-- > at; ) {                          /* walk backwards */
        for (int bit = 0; bit < 8; bit++) state = state & 0x80000000u ? (state ^ 0xedb88320u) << 1 | 1 : state << 1;
        if (i >= at + 4) state ^= data[i];
    }
    state ^= before;
    for (int i = 0; i < 4; i++) data[at + (size_t)i] = (uint8_t)(state >> (8 * i));
}

enum { CONTROLLER_DONE = 0xfd00 };

void drive_ieee_make_roms(drive_ieee *d)
{
    uint8_t *rom = d->memory + 0xc000;
    memset(rom, 0xaa, 0x4000);
    if (d->msd) {
        /* What ZoomBlaster reads to know the MSD, and checks before its own
         * programs run (see dos_2_3_msd in src/disk_transfer.c). The routine
         * at $FE11 that gives port B to the bus works, in short. */
        memcpy(rom + 0x262f, "\xcd.S.D. DOS V2.\xb3t\xc4RIVE", 19);
        rom[0x3ffe] = 0x00; rom[0x3fff] = 0xfe;
        memcpy(rom + 0x3e00, "\x4f\x11\x0d\x48\x8a\x48\x98\x48\x20\xaa\xf2", 11);
        memcpy(rom + 0x3e11, "\x20\x33\xfe\x27\x03\xa2\x80\xd0\x2e", 9);
        rom[0x3e33] = 0x60;
        memcpy(rom + 0x3e48, "\x86\x6c\x60", 3);
        memcpy(rom + 0x32ae, "\xa0\x00\xb9\x00\x4c\x30\x08\xc8\xc0\x0c\x90\xf6", 12);
        memcpy(rom + 0x32ec, "\xad\xa9\x4e\x18\x69\x40", 6);
        memcpy(rom + 0x3214, "\xa9\x3f\x85\x02\xaf\x00\x4b\x2f\x02\xfa", 10);
        /* The routines the writer calls; msd_routine below does their work. */
        memcpy(rom + 0x3733, "\xad\x8a\x4e\x0d\x8b\x4e", 6);
        memcpy(rom + 0x3693, "\xa8\xa6\xb0\xbd\x88\x4e", 6);
        memcpy(rom + 0x3e1a, "\x20\x33\xfe\xc7\x14\x77\x03", 7);
        memcpy(rom + 0x3321, "\xa2\x5a\x8e\xae\x4e\xa2\x06", 7);
        memcpy(rom + 0x37ef, "\x20\x25\xfe\xa5\x01\x29\x04\x60", 8);
        memcpy(rom + 0x352a, "\xa9\x00\xa8\x51\x42\xc8\xd0\xfb", 8);
        memcpy(rom + 0x3b28, "\xad\xb1\x4e\xf0\x01\x60\x85\x42", 8);
        memcpy(rom + 0x34dc, "\x20\x46\xf4\xf0\x01\x60\xa2\x08", 8);
        memcpy(rom + 0x3533, "\xa9\x00\x85\x40\x85\x42\x8d\xb0", 8);
        memcpy(rom + 0x3383, "\xac\xa8\x4e\xad\xab\x4e\xc9\x30\xf0\x16\xb9\x24", 12);
        return;
    }
    if (d->rom_magic != 0xf2e9) memcpy(rom + 0x2f93, "\xc3" "BM DOS V2.\xb7t\xc4RIVE", 17);
    rom[0x3ffe] = (uint8_t)d->rom_magic; rom[0x3fff] = (uint8_t)(d->rom_magic >> 8);
    if (d->rom_magic == 0xf2e9 && !d->odd_dos) {
        /* What ZoomBlaster's fast reader checks in the 8050's DOS 2.5 */
        memcpy(rom + 0x1804, "\x11\x12\x13\x20\x21\x22\x23\x30\x31\x32\x33\x40", 12);
        memcpy(rom + 0x188f, "\xa6\xab\x68\x8d\x3e\x43\x9d\x03\x10\x9d\x50\x43\x60", 13);
        memcpy(rom + 0x19dc, "\x0a\x0a\x0a\xa8\xa5\x13\x99\x23\x10\xa5\x14\x99\x24\x10\xa5\x12"
                             "\x0a\xaa\xbd\x42\x43\x99\x21\x10\xbd\x43\x43\x99\x22\x10\x60", 31);
        memcpy(rom + 0x344d, "\x2c\x82\x02\x10\xfb\xb5\xbf\x49\xff\x8d\x02\x02", 12);
    } else if (!d->odd_dos) {
        /* The same in DOS 2.7 */
        memcpy(rom + 0x1bde, "\x11\x12\x13\x20\x21\x22\x23\x30\x31\x32\x33\x40", 12);
        memcpy(rom + 0x1c69, "\xa6\xab\x68\x8d\x3e\x43\x9d\x03\x10\x9d\x50\x43\x60", 13);
        memcpy(rom + 0x1db1, "\x0a\x0a\x0a\xa8\xa5\x13\x99\x23\x10\xa5\x14\x99\x24\x10\xa5\x12"
                             "\x0a\xaa\xbd\x42\x43\x99\x21\x10\xbd\x43\x43\x99\x22\x10\x60", 31);
        memcpy(rom + 0x0775, "\x2c\x82\x02\x10\xfb\xb5\xbf\x49\xff\x8d\x02\x02", 12);
    }
    give_checksum(rom, 0x2000, 0x100, d->dos_checksums[0]);
    give_checksum(rom + 0x2000, 0x2000, 0x100, d->dos_checksums[1]);
    for (int i = 0; i < 2048; i++) d->controller_rom[i] = (uint8_t)(i * 7 + (i >> 8));
    memcpy(d->controller_rom + 0x400, "\x10\xfc\x00\xfd", 4);
    if (d->controller_rom_size) give_checksum(d->controller_rom + 2048 - d->controller_rom_size, d->controller_rom_size, 0x700 - (2048 - d->controller_rom_size), d->controller_checksum);
}

/* The bus as the drive's own chips drive it, from $0280 and $0202. While ATN
 * is pulled and not acknowledged, the drive's hardware holds NRFD and NDAC. */
static void lines_from_chips(drive_ieee *d)
{
    uint8_t pad = d->memory[0x280];
    if (d->msd) {
        /* The MSD's ports: $02 bit 0 DAV, 1 EOI, 2 NRFD, 3 NDAC (0 = pulled);
         * $03 bit 3 talking: then it drives DAV, EOI and the data ($01,
         * inverted), else NRFD and NDAC. */
        uint8_t c = d->memory[2];
        if (d->memory[3] & 8) { d->lines = (uint8_t)((c & 1 ? 0 : IEEE_LINE_DAV) | (c & 2 ? 0 : IEEE_LINE_EOI)); d->data = d->memory[3] & 4 ? 0 : (uint8_t)~d->memory[1]; }
        else { d->lines = (uint8_t)((c & 4 ? 0 : IEEE_LINE_NRFD) | (c & 8 ? 0 : IEEE_LINE_NDAC)); d->data = 0; }
        return;
    }
    d->lines = (uint8_t)((pad & 2 ? IEEE_LINE_NDAC : 0) | (pad & 4 ? 0 : IEEE_LINE_NRFD) | (pad & 8 ? 0 : IEEE_LINE_EOI) | (pad & 0x10 ? 0 : IEEE_LINE_DAV));
    if ((d->host_lines & IEEE_LINE_ATN) && !(pad & 1)) d->lines |= IEEE_LINE_NDAC | IEEE_LINE_NRFD;
    d->data = (uint8_t)~d->memory[0x202];
}

static uint8_t dos_read(void *owner, uint16_t address)
{
    drive_ieee *d = owner;
    uint8_t low = d->host_lines | d->lines;
    if (d->msd && address < 4) {
        uint8_t v = d->memory[address];
        if (address == 0) return (uint8_t)((v & ~4) | (d->host_lines & IEEE_LINE_ATN ? 4 : 0));
        if (address == 1) return d->memory[3] & 4 ? 0x5a : (uint8_t)(v & ~(d->host_data | d->data));   /* or the disk's */
        if (address == 2) return (uint8_t)(v & ~((low & IEEE_LINE_DAV ? 1 : 0) | (low & IEEE_LINE_EOI ? 2 : 0) | (low & IEEE_LINE_NRFD ? 4 : 0) | (low & IEEE_LINE_NDAC ? 8 : 0)));
        return v;
    }
    if (d->msd) return d->memory[address];
    if (address == 0x200) return (uint8_t)~(d->host_data | d->data);
    if (address == 0x280) return (uint8_t)((d->memory[0x280] & 0x1f) | (low & IEEE_LINE_EOI ? 0 : 0x20) | (low & IEEE_LINE_DAV ? 0 : 0x40) | (d->host_lines & IEEE_LINE_ATN ? 0x80 : 0));
    if (address == 0x282) return (uint8_t)((d->memory[0x282] & 0x3f) | (low & IEEE_LINE_NDAC ? 0 : 0x40) | (low & IEEE_LINE_NRFD ? 0 : 0x80));
    return d->memory[address];
}
static void dos_write(void *owner, uint16_t address, uint8_t value)
{
    drive_ieee *d = owner;
    if (address >= 0xc000) return;
    d->memory[address] = value;
    if (d->msd) { if (address < 4) { d->touched_bus = true; if (d->live) lines_from_chips(d); } return; }
    if (address == 0x280 || address == 0x202) { d->touched_bus = true; if (d->live) lines_from_chips(d); }
}
/* 1 KB of the shared memory at a time, in the DOS's view at $1000, $2000, ... */
static uint8_t *controller_place(drive_ieee *d, uint16_t address)
{
    address &= 0x1fff;                                          /* a 6504 has no more address lines */
    if (address < 0x200) return d->controller_page_0 + address;
    if (address >= 0x400 && address < 0x1400) return d->memory + (((address - 0x400) >> 10) + 1) * 0x1000 + (address & 0x3ff);
    return address >= 0x1800 ? d->controller_rom + (address & 0x7ff) : NULL;
}
static uint8_t controller_read(void *owner, uint16_t address) { uint8_t *at = controller_place(owner, address); return at ? *at : 0xff; }
static void controller_write(void *owner, uint16_t address, uint8_t value) { uint8_t *at = controller_place(owner, address); if (at && (address & 0x1fff) < 0x1400) *at = value; }

static uint8_t msd_latch(void *owner, uint16_t address) { return ((drive_ieee *)owner)->memory[address]; }

/* Runs until it jumps or returns to `end`; returns how long that took. */
static uint64_t run_program(drive_ieee *d, bool controller, uint16_t from, uint16_t end)
{
    memset(&d->cpu, 0, sizeof d->cpu);
    d->cpu.owner = d; d->cpu.read = controller ? controller_read : dos_read; d->cpu.write = controller ? controller_write : dos_write;
    d->cpu.stack_pointer = 0x3d; d->cpu.program_counter = from;
    d->cpu.rockwell = d->msd; d->cpu.read_latch = d->msd ? msd_latch : NULL;
    d->cpu.write(d, 0x13e, (uint8_t)(end - 1)); d->cpu.write(d, 0x13f, (uint8_t)((end - 1) >> 8));
    while (d->cpu.program_counter != end) {
        cpu6502_step(&d->cpu);
        if (!controller && d->touched_bus) break;           /* it carries on in step with the bus */
        if (d->cpu.cycles > 20000000) { d->frozen = true; break; }
    }
    return d->cpu.cycles;
}

static void start_job(drive_ieee *d, uint8_t job)
{
    if (d->controller_crashes && job == 0xd0) { d->job_done_us = 0; d->memory[0x1003] = job; }
    else if (job == 0xd0) { d->job_done_us = d->now_us + run_program(d, true, 0x500, CONTROLLER_DONE); d->job_answer = d->cpu.a; d->memory[0x1003] = job; }
    else if (job == 0xb1) { d->job_done_us = d->now_us + (d->drives == 1 ? 200 : 900000); d->job_answer = 3; }
}

static void read_block(drive_ieee *d, int drive, int track, int sector)
{
    int block = 0, error = 1;
    static const struct { int code; const char *text; } text[16] = {
        [2] = {20, "READ ERROR"}, [3] = {21, "READ ERROR"}, [4] = {22, "READ ERROR"}, [5] = {23, "READ ERROR"},
        [7] = {22, "READ ERROR"}, [9] = {27, "READ ERROR"}, [11] = {29, "DISK ID MISMATCH"}, [15] = {74, "DRIVE NOT READY"} };
    if (d->freeze_at_block && ++d->blocks_read >= d->freeze_at_block) { d->frozen = true; d->freeze_at_block = 0; return; }
    if (track < 1 || track > track_count(d) || sector < 0 || sector >= sectors_on_track(d, track)) { set_status(d, 66, "ILLEGAL TRACK OR SECTOR", track, sector); return; }
    if (drive < 0 || drive >= d->drives || !d->image[drive]) { set_status(d, 74, "DRIVE NOT READY", 0, 0); return; }
    for (int t = 1; t < track; t++) block += sectors_on_track(d, t);
    block += sector;
    if (d->errors[drive]) error = d->errors[drive][block];
    if (error == 14) error = 1;
    if (d->msd && error == 11) error = 2;         /* another disk's ID: its DOS does not find the header */
    if (error == 1) {
        /* A turn takes 200 ms; wait until the sector comes round and has passed. */
        uint64_t sector_us = 200000 / (uint64_t)sectors_on_track(d, track), ready = d->now_us + d->job_delay_us;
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
    for (int t = 1; t < track && t <= track_count(d); t++) block += sectors_on_track(d, t);
    if (drive >= 0 && drive < d->drives && d->errors[drive] && track >= 1 && track <= track_count(d)) error = d->errors[drive][block];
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
    for (int t = 1; t < 39; t++) blocks += (size_t)sectors_on_track(d, t);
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

static uint8_t *sector_at(drive_ieee *d, int drive, int track, int sector)
{
    size_t block = (size_t)sector;
    for (int t = 1; t < track; t++) block += (size_t)sectors_on_track(d, t);
    return d->image[drive] + 256 * block;
}

/* The 8050's directory is on track 39, sectors 1 to 28; the MSD's, like the
 * 1541's, on track 18, sectors 1 to 18. */
static int directory_track(const drive_ieee *d) { return d->msd ? 18 : 39; }
static int last_directory_sector(const drive_ieee *d) { return d->msd ? 18 : 28; }

/* A sector is in use if the directory leads there. Returns how many are free. */
static int find_used(drive_ieee *d, int drive)
{
    int free_blocks = 0;
    memset(d->used, 0, sizeof d->used);
    for (int s = 0; s <= last_directory_sector(d); s++) {      /* the directory, and the free space map */
        d->used[(sector_at(d, drive, directory_track(d), s) - d->image[drive]) / 256] = true;
        if (!d->msd && s < 12 && s % 3 == 0) d->used[(sector_at(d, drive, 38, s) - d->image[drive]) / 256] = true;
    }
    for (int s = 1; s <= last_directory_sector(d); s++) {
        uint8_t *directory = sector_at(d, drive, directory_track(d), s);
        for (int at = 0; at < 256; at += 32) {
            int t = directory[at + 3], k = directory[at + 4];
            if (!directory[at + 2]) continue;
            while (t >= 1 && t <= track_count(d) && k < sectors_on_track(d, t)) {
                uint8_t *data = sector_at(d, drive, t, k);
                size_t block = (size_t)(data - d->image[drive]) / 256;
                if (d->used[block]) break;
                d->used[block] = true; t = data[0]; k = data[1];
            }
            if ((directory[at + 2] & 7) == 4) {                 /* REL: the index of indexes, and the indexes */
                t = directory[at + 21]; k = directory[at + 22];
                if (t >= 1 && t <= track_count(d) && k < sectors_on_track(d, t)) {
                    const uint8_t *super = sector_at(d, drive, t, k);
                    d->used[(super - d->image[drive]) / 256] = true;
                    for (int g = 3; g < 255 && super[g]; g += 2)
                        for (t = super[g], k = super[g + 1]; t >= 1 && t <= track_count(d) && k < sectors_on_track(d, t); ) {
                            const uint8_t *index = sector_at(d, drive, t, k);
                            size_t block = (size_t)(index - d->image[drive]) / 256;
                            if (d->used[block]) break;
                            d->used[block] = true; t = index[0]; k = index[1];
                        }
                }
            }
        }
        if (!directory[0]) break;
    }
    for (int t = 1, block = 0; t <= track_count(d); t++) for (int s = 0; s < sectors_on_track(d, t); s++, block++) free_blocks += !d->used[block];
    return free_blocks;
}

static bool next_free(drive_ieee *d, int drive, int *track, int *sector)
{
    for (int step = 0; step < track_count(d); step++) {
        int t = d->msd ? (step < 17 ? 17 - step : step + 2) : step < 38 ? 38 - step : step + 1;
        for (int i = 0; i < sectors_on_track(d, t); i++) {
            int s = (*sector + 5 + i) % sectors_on_track(d, t);
            size_t block = (size_t)(sector_at(d, drive, t, s) - d->image[drive]) / 256;
            if (!d->used[block]) { d->used[block] = true; *track = t; *sector = s; return true; }
        }
    }
    return false;
}

/* Finds a file by name, or with name NULL an empty place for one. */
static uint8_t *find_entry(drive_ieee *d, int drive, const uint8_t *name, size_t length)
{
    int track = directory_track(d);
    for (int s = 1; s <= last_directory_sector(d); s++) {
        uint8_t *directory = sector_at(d, drive, track, s);
        for (int at = 0; at < 256; at += 32) {
            if (!name) { if (!directory[at + 2]) return directory + at; continue; }
            if (directory[at + 2] && !memcmp(directory + at + 5, name, length) && (length == 16 || directory[at + 5 + length] == 0xa0)) return directory + at;
        }
        if (!directory[0]) {
            if (name || s == last_directory_sector(d)) return NULL;
            directory[0] = (uint8_t)track; directory[1] = (uint8_t)(s + 1);
            memset(sector_at(d, drive, track, s + 1), 0, 256); sector_at(d, drive, track, s + 1)[1] = 0xff;
        }
    }
    return NULL;
}

static void read_file(drive_ieee *d, int drive, const uint8_t *name, size_t length)
{
    const uint8_t *entry = find_entry(d, drive, name, length);
    int t, s;
    d->listing_length = d->buffer_position = 0; d->reading_channel = d->channel;
    if (!entry) { set_status(d, 62, "FILE NOT FOUND", 0, 0); return; }
    for (t = entry[3], s = entry[4]; t && d->listing_length < sizeof d->listing - 254; ) {
        const uint8_t *data = sector_at(d, drive, t, s);
        size_t used = data[0] ? 254 : data[1] - 1u;
        memcpy(d->listing + d->listing_length, data + 2, used); d->listing_length += used;
        t = data[0]; s = data[1];
    }
    set_status(d, 0, " OK", 0, 0);
}

/* "0:NAME,P,W", and what a C64 sends for SAVE (channel 1) and LOAD: "NAME" */
static void open_file(drive_ieee *d)
{
    uint8_t *name, *comma;
    int drive = d->open_name[0] == '1' && d->open_name[1] == ':';
    if (d->open_length > 1 && d->open_name[1] == ':') { } else { memmove(d->open_name + 2, d->open_name, 60); memcpy(d->open_name, "0:", 2); d->open_length += 2; }
    if (d->channel == 1 && !memchr(d->open_name, ',', d->open_length)) { memcpy(d->open_name + d->open_length, ",P,W", 4); d->open_length += 4; }
    name = d->open_name + 2; comma = memchr(d->open_name, ',', d->open_length);
    if (!comma) { read_file(d, drive, name, d->open_length - 2); return; }
    d->file_channel = d->channel;
    if (d->open_length < 4 || d->open_name[1] != ':' || !comma || comma + 4 != d->open_name + d->open_length) { set_status(d, 33, "SYNTAX ERROR", 0, 0); return; }
    d->busy_until_us = d->now_us + 400000;
    if (d->write_protected) { set_status(d, 26, "WRITE PROTECT ON", 39, 1); return; }
    if (find_entry(d, drive, name, (size_t)(comma - name))) { set_status(d, 63, "FILE EXISTS", 0, 0); return; }
    if (!find_used(d, drive)) { set_status(d, 72, "DISK FULL", 0, 0); return; }
    d->entry = find_entry(d, drive, NULL, 0);
    d->file_sector = 0; next_free(d, drive, &d->file_track, &d->file_sector);
    memset(d->entry + 2, 0, 30); memset(d->entry + 5, 0xa0, 16);
    memcpy(d->entry + 5, name, (size_t)(comma - name));
    d->entry[2] = comma[1] == 'S' ? 1 : comma[1] == 'U' ? 3 : 2;
    d->entry[3] = (uint8_t)d->file_track; d->entry[4] = (uint8_t)d->file_sector;
    d->entry_drive = drive; d->file_count = 0; d->file_blocks = 0; d->file_full = d->file_deaf = false;
    set_status(d, 0, " OK", 0, 0);
}

static void save_file_block(drive_ieee *d, bool last)
{
    int drive = d->entry_drive, next_track = 0, next_sector = d->file_sector;
    uint8_t *out = sector_at(d, drive, d->file_track, d->file_sector);
    size_t block = (size_t)(out - d->image[drive]) / 256;
    bool spoiled = d->errors[drive] && d->errors[drive][block] == 14;        /* fails silently */
    if (!last && !next_free(d, drive, &next_track, &next_sector)) { d->file_full = true; set_status(d, 72, "DISK FULL", 0, 0); return; }
    memcpy(out + 2, d->file_block, 254);
    out[0] = (uint8_t)next_track; out[1] = (uint8_t)(last ? d->file_count + 1 : next_sector);
    if (spoiled) out[100] ^= 0xff;
    d->file_track = next_track; d->file_sector = next_sector; d->file_count = 0; d->file_blocks++;
    d->busy_until_us = d->attention_ended_us = d->now_us + 300000;
}

static void close_file(drive_ieee *d)
{
    if (!d->entry) return;
    if (!d->file_full) {
        if (!d->file_count) d->file_block[d->file_count++] = 13;
        save_file_block(d, true);
        d->entry[2] |= 0x80; d->entry[30] = (uint8_t)d->file_blocks; d->entry[31] = (uint8_t)(d->file_blocks >> 8);
    }
    d->entry = NULL;
}

static void scratch(drive_ieee *d, int drive, const uint8_t *name, size_t length)
{
    uint8_t *entry;
    int count = 0;
    d->busy_until_us = d->now_us + 1500000;
    if (d->write_protected) { set_status(d, 26, "WRITE PROTECT ON", 39, 1); return; }
    while ((entry = find_entry(d, drive, name, length)) != NULL && !(entry[2] & 0x40)) {
        /* The MSD's DOS frees the file's sectors in the BAM (18/0), as a 1541 does. */
        if (d->msd && (entry[2] & 0x80)) {
            uint8_t *bam = sector_at(d, drive, 18, 0);
            for (int t = entry[3], sct = entry[4], steps = 0; t >= 1 && t <= 35 && sct < sectors_on_track(d, t) && steps < 800; steps++) {
                uint8_t *block = sector_at(d, drive, t, sct);
                d->used[(size_t)(block - d->image[drive]) / 256] = false;
                if (!(bam[4 * t + 1 + sct / 8] & (1 << (sct % 8)))) { bam[4 * t + 1 + sct / 8] |= (uint8_t)(1 << (sct % 8)); bam[4 * t]++; }
                t = block[0]; sct = block[1];
            }
        }
        entry[2] = 0; count++;
    }
    set_status(d, 1, "FILES SCRATCHED", count, 0);
}

/* An MSD's disk is a 1541 disk: the header and free space map at 18/0, the
 * directory from 18/1 on. */
static void msd_list_directory(drive_ieee *d, int drive)
{
    static const char types[][4] = { "DEL", "SEQ", "PRG", "USR", "REL", "???", "???", "???" };
    const uint8_t *header;
    uint8_t *out = d->listing;
    size_t n;
    int free_blocks = 0, t, k, hops = 0;
    d->listing_length = 0; d->buffer_position = 0;
    d->busy_until_us = d->now_us + 300000;
    if (drive >= d->drives || !d->image[drive]) { set_status(d, 74, "DRIVE NOT READY", 0, 0); return; }
    if (d->blank) { d->busy_until_us = d->now_us + 3000000; set_status(d, 21, "READ ERROR", 18, 0); return; }
    header = sector_at(d, drive, 18, 0);
    memcpy(out, "\x01\x04\x01\x01", 4); out[4] = (uint8_t)drive; out[5] = 0; out[6] = 0x12; out[7] = '"';
    for (int i = 0; i < 16; i++) out[8 + i] = header[0x90 + i] == 0xa0 ? ' ' : header[0x90 + i];
    out[24] = '"'; out[25] = ' '; memcpy(out + 26, header + 0xa2, 5); out[28] = ' '; out[31] = 0;
    n = 32;
    for (t = header[0], k = header[1]; t == 18 && k < 19 && hops++ < 19; ) {
        const uint8_t *directory = sector_at(d, drive, t, k);
        for (int at = 0; at < 256 && n < sizeof d->listing - 64; at += 32) {
            const uint8_t *e = directory + at;
            char line[40], name[17] = "";
            if (!e[2]) continue;
            for (int i = 0; i < 16 && e[5 + i] != 0xa0; i++) name[i] = (char)e[5 + i], name[i + 1] = 0;
            snprintf(line, sizeof line, " \"%s\"%*s%c%s%c", name, 17 - (int)strlen(name), "", e[2] & 0x80 ? ' ' : '*', types[e[2] & 7], e[2] & 0x40 ? '<' : ' ');
            memset(out + n, ' ', 32); out[n] = out[n + 1] = 1; out[n + 2] = e[30]; out[n + 3] = e[31];
            memcpy(out + n + 4, line, strlen(line) < 27 ? strlen(line) : 27); out[n + 31] = 0; n += 32;
        }
        t = directory[0]; k = directory[1];
    }
    for (t = 1; t <= 35; t++) if (t != 18) free_blocks += header[4 * t];
    out[n] = out[n + 1] = 1; out[n + 2] = (uint8_t)free_blocks; out[n + 3] = (uint8_t)(free_blocks >> 8);
    memcpy(out + n + 4, "BLOCKS FREE.             \0\0\0", 28); n += 32;
    d->listing_length = n;
    set_status(d, 0, " OK", 0, 0);
}

static void list_directory(drive_ieee *d, int drive)
{
    if (d->msd) { msd_list_directory(d, drive); return; }
    {
    static const char types[][4] = { "DEL", "SEQ", "PRG", "USR", "REL", "???", "???", "???" };
    int free_blocks;
    size_t blocks = 0, n;
    const uint8_t *header;
    uint8_t *out = d->listing;
    d->listing_length = 0; d->buffer_position = 0;
    d->busy_until_us = d->now_us + 300000;
    if (drive >= d->drives || !d->image[drive]) { set_status(d, 74, "DRIVE NOT READY", 0, 0); return; }
    if (d->blank) { d->busy_until_us = d->now_us + 3000000; set_status(d, 21, "READ ERROR", 39, 0); return; }
    for (int t = 1; t < 39; t++) blocks += (size_t)sectors_on_track(d, t);
    header = d->image[drive] + 256 * blocks;
    memcpy(out, "\x01\x04\x01\x01", 4); out[4] = (uint8_t)drive; out[5] = 0; out[6] = 0x12; out[7] = '"';
    for (int i = 0; i < 16; i++) out[8 + i] = header[6 + i] == 0xa0 ? ' ' : header[6 + i];
    out[24] = '"'; out[25] = ' '; memcpy(out + 26, header + 24, 5); out[28] = ' '; out[31] = 0;
    n = 32;
    for (int s = 1; s < 29; s++) {
        const uint8_t *directory = sector_at(d, drive, 39, s);
        for (int at = 0; at < 256 && n < sizeof d->listing - 64; at += 32) {
            const uint8_t *e = directory + at;
            char line[40], name[17] = "";
            if (!e[2]) continue;
            for (int i = 0; i < 16 && e[5 + i] != 0xa0; i++) name[i] = (char)e[5 + i], name[i + 1] = 0;
            snprintf(line, sizeof line, " \"%s\"%*s%c%s%c", name, 17 - (int)strlen(name), "", e[2] & 0x80 ? ' ' : '*', types[e[2] & 7], e[2] & 0x40 ? '<' : ' ');
            memset(out + n, ' ', 32); out[n] = out[n + 1] = 1; out[n + 2] = e[30]; out[n + 3] = e[31];
            memcpy(out + n + 4, line, strlen(line) < 27 ? strlen(line) : 27); out[n + 31] = 0; n += 32;
        }
        if (!directory[0]) break;
    }
    free_blocks = find_used(d, drive);
    out[n] = out[n + 1] = 1; out[n + 2] = (uint8_t)free_blocks; out[n + 3] = (uint8_t)(free_blocks >> 8);
    memcpy(out + n + 4, "BLOCKS FREE.             \0\0\0", 28); n += 32;
    d->listing_length = n;
    set_status(d, 0, " OK", 0, 0);
    }
}

static void run_command(drive_ieee *d)
{
    char *text = (char *)d->command;
    int a, b, c, e;
    bool count_dropped = d->command_length == 6 && !memcmp(text, "M-R", 3) && d->command[5] == '\r';
    d->command[d->command_length < 63 ? d->command_length : 63] = 0;
    while (d->command_length && text[d->command_length - 1] == '\r' && memcmp(text, "M-W", 3)) text[--d->command_length] = 0;
    if (d->command_length >= 5 && !memcmp(text, "M-R", 3)) {
        uint16_t address = (uint16_t)(d->command[3] | d->command[4] << 8);
        int count = d->command_length > 5 && !d->one_byte_only ? d->command[5] : 1;
        if (d->job_done_us && d->now_us >= d->job_done_us) { d->job_done_us = 0; d->memory[0x1003] = d->job_answer; }
        d->status_length = (size_t)count < sizeof d->status ? (size_t)count : sizeof d->status;
        for (int i = 0; i < count && i < (int)sizeof d->status; i++) d->status[i] = d->memory[(uint16_t)(address + i)];
        if (count_dropped) { d->status[1] = '\r'; d->status_length = 2; }   /* as a real 8050 does */
        d->status_position = 0; d->status_is_memory = true;
    } else if (sscanf(text, "U1:%d %d %d %d", &a, &b, &c, &e) == 4 || sscanf(text, "U1 %d %d %d %d", &a, &b, &c, &e) == 4) {
        read_block(d, b, c, e);
    } else if (sscanf(text, "U2:%d %d %d %d", &a, &b, &c, &e) == 4) {
        write_block(d, b, c, e);
    } else if (sscanf(text, "B-P:%d %d", &a, &b) == 2 || sscanf(text, "B-P %d %d", &a, &b) == 2) {
        d->buffer_position = (size_t)(b & 255); set_status(d, 0, " OK", 0, 0);
    } else if (text[0] == 'N' && strchr(text, ':')) {
        format_disk(d, text[1] == '1', strchr(text, ':') + 1);
    } else if (d->command_length == 8 && !memcmp(text, "M-W\x0c\0\x02", 6)) {
        d->device_number = d->command[6] & 31;
    } else if (d->command_length > 6 && !memcmp(text, "M-W", 3)) {
        uint16_t address = (uint16_t)(d->command[3] | d->command[4] << 8);
        for (int i = 0; i < d->command[5] && i + 6 < (int)d->command_length; i++) dos_write(d, (uint16_t)(address + i), d->command[6 + i]);
        if (address == 0x1003) start_job(d, d->command[6]);
    } else if (d->command_length >= 5 && !memcmp(text, "M-E", 3)) {
        uint64_t cycles;
        d->touched_bus = false;
        cycles = run_program(d, false, (uint16_t)(d->command[3] | d->command[4] << 8), 0xc200);
        if (d->touched_bus) { d->live_pending = true; d->live_clock_us = d->now_us + cycles; d->live_programs++; }
        else d->busy_until_us = d->now_us + cycles;
        set_status(d, 0, " OK", 0, 0);
    } else if (text[0] == 'R' && strchr(text, '=') && strchr(strchr(text, '='), ':')) {
        uint8_t *new_name = d->command + 3, *equals = (uint8_t *)strchr(text, '='), *old_name = (uint8_t *)strchr((char *)equals, ':') + 1, *entry;
        size_t new_length = (size_t)(equals - new_name), old_length = d->command_length - (size_t)(old_name - d->command);
        d->busy_until_us = d->now_us + 800000;
        if (d->write_protected) set_status(d, 26, "WRITE PROTECT ON", 39, 1);
        else if (find_entry(d, text[1] == '1', new_name, new_length)) set_status(d, 63, "FILE EXISTS", 0, 0);
        else if (!(entry = find_entry(d, text[1] == '1', old_name, old_length))) set_status(d, 62, "FILE NOT FOUND", 0, 0);
        else { memset(entry + 5, 0xa0, 16); memcpy(entry + 5, new_name, new_length); set_status(d, 0, " OK", 0, 0); }
    } else if (text[0] == 'V') {
        for (int s = 1, drive = text[1] == '1'; s < 29; s++) {
            uint8_t *directory = sector_at(d, drive, 39, s);
            for (int at = 0; at < 256; at += 32) if (directory[at + 2] && !(directory[at + 2] & 0x80)) directory[at + 2] = 0;
            if (!directory[0]) break;
        }
        d->busy_until_us = d->now_us + 60000000;
        set_status(d, 0, " OK", 0, 0);
    } else if (text[0] == 'S' && d->command_length > 3 && text[2] == ':') {
        scratch(d, text[1] == '1', d->command + 3, d->command_length - 3);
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
    else if (d->opening && d->open_length && d->open_name[0] != '#') { d->opening = false; open_file(d); }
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
        if ((byte & 0xf0) == 0xe0) { if (memcmp(d->status, "62", 2)) set_status(d, 0, " OK", 0, 0); if (d->channel == d->file_channel) close_file(d); if (d->channel == d->reading_channel) d->reading_channel = -1; }
        return;
    }
    if (!d->listening) return;
    if ((byte & 0x3f) == 0x3f && d->now_us < d->attention_ended_us + 3000) {
        d->dice = d->dice * 1103515245u + 12345u;
        if ((d->dice >> 16) % 100 < d->shaky_percent) {
            /* Seen on a real SFD-1001: the rest of the file was taken without a
             * word of complaint, and went nowhere. */
            if (d->entry && d->channel == d->file_channel) { d->file_deaf = true; return; }
            if (byte == 0x3f) { finish_listening(d); return; }      /* taken for UNLISTEN */
            if (byte == 0xbf) return;                               /* lost */
            byte &= 0xf8;                                           /* misread */
        }
    }
    if (d->opening) { if (d->open_length < sizeof d->open_name) d->open_name[d->open_length++] = byte; }
    else if (d->channel == 15) { if (d->command_length < 60) d->command[d->command_length++] = byte; }
    else if (d->entry && d->channel == d->file_channel) {
        if (d->file_full || d->file_deaf) return;
        if (d->file_count == 254) save_file_block(d, false);
        if (d->entry && !d->file_full) d->file_block[d->file_count++] = byte;
    } else if (d->channel == 2) { d->buffer[d->buffer_position] = byte; d->buffer_position = (d->buffer_position + 1) & 255; }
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
    if (d->channel == 0 || d->channel == d->reading_channel) {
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
    else if (d->channel == 0 || d->channel == d->reading_channel) d->buffer_position++;
    else d->buffer_position = (d->buffer_position + 1) & 255;
}

/* ---- the disk controller, for programs that queue jobs themselves ----
 * As in Commodore's source of the controller: jobs on the track under the head
 * come first (QUE); of those, it reads the next header that passes and takes
 * the job whose sector comes first, at least two sectors on (FSNUM). Only then
 * does it step to another track. A sector's data ends 0.8 ms before the next
 * header, and the controller needs 0.3 ms from one job to the next. */
static const uint8_t buffer_pages[15] = { 0x11, 0x12, 0x13, 0x20, 0x21, 0x22, 0x23, 0x30, 0x31, 0x32, 0x33, 0x40, 0x41, 0x42, 0x43 };

static bool read_job(const drive_ieee *d, int slot, int *track, int *sector, int *drive)
{
    uint8_t job = d->memory[0x1003 + slot];
    const uint8_t *header = d->memory + 0x1021 + 8 * slot;
    if ((job & 0xf0) != 0x80 && (job & 0xf0) != 0x90) return false;
    *track = header[2]; *sector = header[3]; *drive = job & 1;
    return true;
}

static void run_controller(drive_ieee *d)
{
    int chosen = -1, track = 0, sector = 0, drive = 0, best = 1000;
    if (d->controller_slot >= 0) {
        if (d->now_us < d->controller_done_us) return;
        d->memory[0x1003 + d->controller_slot] = d->controller_answer;
        d->controller_slot = -1; d->controller_free_us = d->now_us + 300;
        return;
    }
    if (d->now_us < d->controller_free_us) return;
    for (int slot = 14; slot >= 0; slot--) {                 /* QUE: the track under the head first */
        int t, s, v;
        if (!read_job(d, slot, &t, &s, &v)) continue;
        if (t == d->controller_track[v]) { chosen = slot; track = t; drive = v; break; }
        chosen = slot; track = t; drive = v;                   /* else the last one seen: the lowest */
    }
    if (chosen < 0) return;
    d->controller_jobs++;
    if (track < 1 || track > track_count(d) || drive >= d->drives || !d->image[drive]) {
        d->controller_slot = chosen;
        d->controller_answer = drive >= d->drives || !d->image[drive] ? 15 : 2;
        d->controller_done_us = d->now_us + 400000;
        return;
    }
    if (track != d->controller_track[drive]) {                /* step there, then look again */
        d->controller_free_us = d->now_us + 15000 + 3000 * (uint64_t)abs(track - d->controller_track[drive]);
        d->controller_track[drive] = track;
        return;
    }
    {
        int sectors = sectors_on_track(d, track), block = 0, error = 1;
        uint64_t sector_us = 200000 / (uint64_t)sectors, passing = (d->now_us % 200000 + sector_us - 1) / sector_us, start;
        int next = (int)((passing + 2) % (uint64_t)sectors);
        for (int slot = 14; slot >= 0; slot--) {             /* FSNUM */
            int t, s, v, distance;
            if (!read_job(d, slot, &t, &s, &v) || t != track || v != drive) continue;
            distance = (s - next + sectors) % sectors;
            if (s < sectors && distance < best) { best = distance; chosen = slot; sector = s; }
        }
        d->controller_slot = chosen;
        if (best == 1000) { d->controller_answer = 2; d->controller_done_us = d->now_us + 400000; return; }
        for (int t = 1; t < track; t++) block += sectors_on_track(d, t);
        block += sector;
        if (d->errors[drive]) error = d->errors[drive][block];
        if (error == 14) error = 1;
        if (d->freeze_at_block && ++d->blocks_read >= d->freeze_at_block) { d->frozen = true; d->freeze_at_block = 0; return; }
        start = d->now_us - d->now_us % 200000 + (passing + (uint64_t)best + 2) * sector_us;
        if ((d->memory[0x1003 + chosen] & 0xf0) == 0x90) {
            /* Writing. No check afterwards: a spot that cannot hold data (7)
             * or fails silently (14) says "fine" anyway. */
            if (d->write_protected) { d->controller_answer = 8; d->controller_done_us = d->now_us + 20000; return; }
            if (error == 2 || error == 3) { d->controller_answer = (uint8_t)error; d->controller_done_us = d->now_us + 400000; return; }
            d->controller_done_us = start + sector_us - 800;
            if (error != 7 && error != 14 && d->errors[drive] && d->errors[drive][block] == 14) error = 14;
            if (error != 7 && error != 14) memcpy(d->image[drive] + 256 * (size_t)block, d->memory + buffer_pages[chosen] * 256, 256);
            d->controller_answer = 1;
            return;
        }
        if (error == 1 || error == 5) {
            d->controller_done_us = start + sector_us - 800;
            memcpy(d->memory + buffer_pages[chosen] * 256, d->image[drive] + 256 * (size_t)block, 256);
        } else d->controller_done_us = d->now_us + 400000;
        d->controller_answer = (uint8_t)error;
    }
}

/* ---- the MSD's disk jobs ----
 * Its one processor does them in its timer interrupt, so only while a
 * program lets interrupts in. A job waits for its own sector to come round:
 * it first reads whatever header passes, then looks for its own, then reads
 * the sector and decodes it (msd_decode_us). A write job reads the sector
 * back one turn later. The job leaves port B with the disk ($03 bit 2 and
 * $6C), so a program must give it back to the bus (the DOS's $FE11). */
enum { MSD_TICK_US = 10000, MSD_SETUP_US = 2000 };

static void msd_controller(drive_ieee *d)
{
    int slot, job = 0, track, sector, drive, sectors, block = 0, error = 1;
    uint64_t now = d->now_us, at, sector_us, start;
    if (d->controller_slot >= 0) {
        if (now < d->controller_done_us) return;
        d->memory[0x4c00 + d->controller_slot] = d->controller_answer;
        d->memory[3] |= 4; d->memory[0x6c] = 1;
        d->controller_slot = -1;
        return;
    }
    if (d->cpu.status & 4) return;                           /* interrupts off */
    for (slot = 0; slot < 12; slot++) if ((job = d->memory[0x4c00 + slot]) & 0x80) break;
    if (slot == 12) return;
    at = now + MSD_TICK_US - now % MSD_TICK_US;              /* the next interrupt */
    track = d->memory[0x4c0c + slot]; sector = d->memory[0x4c18 + slot]; drive = job & 1;
    d->controller_slot = slot; d->controller_jobs++;
    if ((job & 0x70) != 0x00 && (job & 0x70) != 0x10) { d->controller_answer = 1; d->controller_done_us = at; return; }
    if (drive >= d->drives) { d->controller_answer = 15; d->controller_done_us = at; return; }
    if (!d->image[drive]) { d->controller_answer = 3; d->controller_done_us = at + 50000; return; }
    if (track < 1 || track > 35) { d->controller_answer = 2; d->controller_done_us = at + 860000; return; }
    sectors = sectors_on_track(d, track);
    if (sector >= sectors) { d->controller_answer = 2; d->controller_done_us = at + 860000; return; }
    if (track != d->controller_track[drive]) { at += 15000 + 3000 * (uint64_t)abs(track - d->controller_track[drive]); d->controller_track[drive] = track; }
    for (int t = 1; t < track; t++) block += sectors_on_track(d, t);
    block += sector;
    if (d->errors[drive]) error = d->errors[drive][block];
    if (error == 11) error = 2;
    if (d->freeze_at_block && ++d->blocks_read >= d->freeze_at_block) { d->frozen = true; d->freeze_at_block = 0; return; }
    if ((job & 0x70) == 0x10 && d->write_protected) { d->controller_answer = 8; d->controller_done_us = at + 1000; return; }
    if (error == 3) { d->controller_answer = 3; d->controller_done_us = at + 25000; return; }
    if (error == 2) { d->controller_answer = 2; d->controller_done_us = at + 860000; return; }
    sector_us = 200000 / (uint64_t)sectors;
    at += sector_us - at % sector_us + MSD_SETUP_US;         /* a header passes, then the search begins */
    start = at - at % 200000 + (uint64_t)sector * sector_us;
    if (start < at) start += 200000;
    d->controller_done_us = start + sector_us - 800;
    if ((job & 0x70) == 0x10) {
        d->controller_done_us += 200000;                    /* and read back */
        if (error != 7 && error != 14) memcpy(d->image[drive] + 256 * (size_t)block, d->memory + 0x4000 + 256 * slot, 256);
        d->controller_answer = error == 7 ? 7 : 1;
        return;
    }
    d->controller_done_us += d->msd_decode_us;
    if (error == 14) error = 1;
    if (error == 1 || error == 5) memcpy(d->memory + 0x4000 + 256 * slot, d->image[drive] + 256 * (size_t)block, 256);
    d->controller_answer = (uint8_t)error;
}

/* The DOS routines that a program calls for writing (see drivecode/
 * fastmsdiw.a65), done here in short, with the time they take on a disk
 * that turns every 200 ms. Returns false at any other address. */
enum { MSD_CHECKSUM_US = 3000, MSD_GCR_US = 12000 };
static bool msd_routine(drive_ieee *d)
{
    uint16_t pc = d->cpu.program_counter;
    int drive = d->memory[0xb0] & 1, track = d->memory[0x4ea5], sector = d->memory[0x4ea6], block = sector, error = 1;
    uint64_t now = d->live_clock_us, sector_us, start;
    uint8_t *flags = &d->cpu.status;
    switch (pc) {
    case 0xf733: case 0xfe1a: break;                         /* motor, port B to the disk */
    case 0xf693:                                            /* the head to track A */
        if (d->cpu.a != d->controller_track[drive]) now += 15000 + 3000 * (uint64_t)abs(d->cpu.a - d->controller_track[drive]);
        d->controller_track[drive] = d->cpu.a;
        break;
    case 0xf321:                                            /* whatever header comes */
        if (drive >= d->drives || !d->image[drive]) { d->cpu.a = 3; *flags |= 1; now += 25000; break; }
        sector_us = 200000 / (uint64_t)sectors_on_track(d, d->controller_track[drive] ? d->controller_track[drive] : 1);
        now += sector_us - now % sector_us + MSD_SETUP_US;
        d->memory[0x4c28] = d->memory[0x4c24 + drive]; d->memory[0x4c29] = d->memory[0x4c26 + drive];
        *flags &= (uint8_t)~1;
        break;
    case 0xf7ef: d->cpu.a = d->write_protected ? 0 : 4; *flags = (uint8_t)((*flags & ~2) | (d->cpu.a ? 0 : 2)); break;
    case 0xf52a: { uint8_t sum = 0; for (int i = 0; i < 256; i++) sum ^= d->memory[d->memory[0x43] * 256 + i]; d->cpu.a = sum; now += MSD_CHECKSUM_US; break; }
    case 0xfb28: if (!d->memory[0x4eb1]) { d->memory[0x4eb1] = 0xbb; now += MSD_GCR_US; } break;
    case 0xf533: d->memory[0x4eb1] = 0; now += MSD_GCR_US; break;   /* back from GCR */
    case 0xf4dc:                                            /* find the sector's header and write behind it */
        if (track < 1 || track > 35 || sector >= sectors_on_track(d, track)) { error = 2; }
        else {
            for (int t = 1; t < track; t++) block += sectors_on_track(d, t);
            if (d->errors[drive]) error = d->errors[drive][block];
            if (error == 11) error = 2;
        }
        if (error == 2 || error == 3) { d->cpu.a = 3; now += 900000; }   /* the DOS gives up after 90 headers */
        else {
            sector_us = 200000 / (uint64_t)sectors_on_track(d, track);
            start = now - now % 200000 + (uint64_t)sector * sector_us;
            if (start < now) start += 200000;
            now = start + sector_us - 800;
            if (error != 7 && error != 14) memcpy(d->image[drive] + 256 * (size_t)block, d->memory + d->memory[0x43] * 256, 256);
            d->cpu.a = 0;
        }
        *flags = (uint8_t)((*flags & ~2) | (d->cpu.a ? 0 : 2));
        break;
    default: return false;
    }
    d->live_clock_us = now;
    /* rts */
    {
        uint8_t low = d->memory[0x100 | (uint8_t)(d->cpu.stack_pointer + 1)], high = d->memory[0x100 | (uint8_t)(d->cpu.stack_pointer + 2)];
        d->cpu.stack_pointer = (uint8_t)(d->cpu.stack_pointer + 2);
        d->cpu.program_counter = (uint16_t)((low | high << 8) + 1);
    }
    return true;
}

/* Runs a program in step with the time. */
static void run_live(drive_ieee *d)
{
    if (d->msd) msd_controller(d); else run_controller(d);
    lines_from_chips(d);
    while (d->live && d->live_clock_us < d->now_us && !d->frozen) {
        if (d->msd && d->cpu.program_counter >= 0xf000 && msd_routine(d)) continue;
        d->live_clock_us += (uint64_t)cpu6502_step(&d->cpu);
        if (d->cpu.program_counter == 0xc200) {
            d->live = false;
            d->lines = 0; d->data = 0;
            d->listening = d->talking = false; d->accept_state = d->talk_state = 0;
            d->busy_until_us = d->now_us;
        }
    }
}

void drive_ieee_run(drive_ieee *d, uint64_t now, uint8_t host, uint8_t host_data)
{
    bool attention = host & IEEE_LINE_ATN;
    if (attention) d->attention_ended_us = now;
    d->now_us = now; d->host_lines = host; d->host_data = host_data;
    if (host & IEEE_LINE_IFC) { if (d->frozen || d->busy_until_us < now) drive_ieee_power_on(d); d->lines = 0; return; }
    if (d->frozen) { d->lines = IEEE_LINE_NDAC | IEEE_LINE_NRFD; return; }
    /* M-E runs once the ATN that ended the command is over */
    if (d->live_pending && !attention && d->accept_state != 2) {
        d->live_pending = false; d->live = true;
        if (d->live_clock_us < now) d->live_clock_us = now;
        if (d->msd) d->live_clock_us += 20000;               /* a real one was seen to take a while */
    }
    if (d->live) { run_live(d); return; }
    if (d->controller_slot >= 0) run_controller(d);         /* a job left behind still finishes */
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
    case 2:
        if (!(host & IEEE_LINE_NDAC)) {
            bool last = (d->lines & IEEE_LINE_EOI) != 0;
            d->lines = 0; d->data = 0; d->talk_state = 0; d->next_step_us = now + 60;
            d->dice = d->dice * 1103515245u + 12345u;
            /* The MSD's DOS looks at NRFD and NDAC in two steps, and may see
             * both released: it thinks nobody took the byte, and stops. */
            if (d->msd && !last && (d->dice >> 16) % 100 < d->msd_race_percent) { d->talking = false; break; }
            byte_taken(d);
        }
        break;
    }
}
