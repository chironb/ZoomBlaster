/* ZoomBlaster test simulator: a Commodore 1581 running its real DOS ROM.
 *
 * Simulates the processor, the parts of the 8520 that the DOS uses, and the
 * WD1772 with a turning disk: every byte arrives when it would arrive. Formatting
 * works too. There is no burst mode.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "drive1581.h"
#include <stdio.h>
#include <string.h>

enum { BYTE_TIME = 64, TURN_BYTES = 6250, TURN = TURN_BYTES * BYTE_TIME, STEP_TIME = 12000 };   /* half microseconds */
enum { HEADER_AT = 40, HEADER_END = 46, DATA_AT = 84, SECTOR_BYTES = 614, FIRST_SECTOR = 32 };
enum { BUSY = 1, WANTS_DATA = 2, LOST = 4, AT_TRACK_0 = 4, BAD_CHECKSUM = 8, NOT_FOUND = 16, PROTECTED = 64 };
enum { TYPE_STEP, TYPE_READ, TYPE_WRITE, TYPE_HEADER, TYPE_FORMAT };

/* ---- the disk under the head ---- */
static int side(const drive1581 *d) { return d->port_a & d->direction_a & 1; }
static bool motor_on(const drive1581 *d) { return (d->direction_a & 4) && !(d->port_a & 4); }
static uint64_t next_passing(const drive1581 *d, int position)
{   /* when this place on the track comes round next */
    uint64_t now = d->time % TURN, then = (uint64_t)position * BYTE_TIME;
    return d->time + (then > now ? then - now : then + TURN - now);
}

static uint16_t checksum(const uint8_t *bytes, int count)
{
    uint16_t sum = 0xb230;                  /* after A1 A1 A1 FE */
    while (count--) {
        sum ^= (uint16_t)(*bytes++ << 8);
        for (int i = 0; i < 8; i++) sum = (uint16_t)(sum << 1 ^ (sum & 0x8000 ? 0x1021 : 0));
    }
    return sum;
}

static int kind_of(uint8_t command)
{
    if (command < 0x80) return TYPE_STEP;
    if (command < 0xa0) return TYPE_READ;
    if (command < 0xc0) return TYPE_WRITE;
    return (command & 0xf0) == 0xc0 ? TYPE_HEADER : TYPE_FORMAT;
}

static void give_up(drive1581 *d) { d->wd_length = 0; d->wd_position = -1; d->wd_next = d->time + 5ull * TURN; }

static void start_command(drive1581 *d, uint8_t command)
{
    uint8_t *states = d->state[d->head][side(d)];
    if ((command & 0xf0) == 0xd0) { d->wd_status &= (uint8_t)~(BUSY | WANTS_DATA); d->wd_next = 0; return; }
    d->wd_command = command; d->wd_status = BUSY; d->wd_position = 0;
    switch (kind_of(command)) {
    case TYPE_STEP: {
        int steps = 0, target = d->head;
        if (command < 0x10) { target = 0; steps = d->head; d->wd_track = 0; }
        else if (command < 0x20) { target = d->head + d->wd_data - d->wd_track; steps = target > d->head ? target - d->head : d->head - target; d->wd_track = d->wd_data; }
        else { steps = 1; target += (command & 0x60) == 0x40 ? 1 : -1; if (command & 0x10) d->wd_track = (uint8_t)(d->wd_track + ((command & 0x60) == 0x40 ? 1 : -1)); }
        d->head = target < 0 ? 0 : target > SIDE_TRACKS_1581 - 1 ? SIDE_TRACKS_1581 - 1 : target;
        d->wd_next = d->time + 200 + (uint64_t)steps * STEP_TIME;
        return;
    }
    case TYPE_READ: case TYPE_WRITE: {
        int sector = d->wd_sector - 1;
        if (kind_of(command) == TYPE_WRITE && d->write_protected) { d->wd_status = PROTECTED; d->wd_next = 0; return; }
        if (!motor_on(d) || sector < 0 || sector >= SECTORS_1581 || d->wd_track != d->head || !states[sector] || states[sector] == 2) { give_up(d); return; }
        d->wd_target = d->data[d->head][side(d)][sector]; d->wd_length = 512;
        if (kind_of(command) == TYPE_WRITE) { states[sector] = 1; d->wd_status |= WANTS_DATA; }
        /* It has to see the header first, and then the data behind it. */
        d->wd_next = next_passing(d, FIRST_SECTOR + sector * SECTOR_BYTES + HEADER_AT - 4) + (DATA_AT - HEADER_AT + 4) * BYTE_TIME;
        return;
    }
    case TYPE_HEADER: {
        uint64_t best = 0; int found = -1;
        for (int i = 0; i < SECTORS_1581 && motor_on(d); i++) {
            uint64_t when;
            if (!states[i] || states[i] == 2) continue;
            when = next_passing(d, FIRST_SECTOR + i * SECTOR_BYTES + HEADER_AT - 4) + 4 * BYTE_TIME;
            if (found < 0 || when < best) { best = when; found = i; }
        }
        if (found < 0) { give_up(d); return; }
        d->wd_header[0] = (uint8_t)d->head; d->wd_header[1] = (uint8_t)side(d); d->wd_header[2] = (uint8_t)(found + 1); d->wd_header[3] = 2;
        d->wd_header[4] = (uint8_t)(checksum(d->wd_header, 4) >> 8); d->wd_header[5] = (uint8_t)checksum(d->wd_header, 4);
        d->wd_target = d->wd_header; d->wd_length = 6; d->wd_next = best;
        return;
    }
    default:
        if (d->write_protected) { d->wd_status = PROTECTED; d->wd_next = 0; return; }
        d->wd_target = d->written_track; d->wd_length = TURN_BYTES; d->wd_status |= WANTS_DATA;
        d->wd_next = next_passing(d, 0);
    }
}

/* What was written while formatting: F5 makes A1, F7 makes a checksum. */
static void read_formatted_track(drive1581 *d)
{
    const uint8_t *t = d->written_track;
    uint8_t *states = d->state[d->head][side(d)];
    int sector = -1;
    memset(states, 0, SECTORS_1581);
    for (int i = 3; i < TURN_BYTES - 516; i++) {
        if (t[i - 1] != 0xf5 || t[i - 2] != 0xf5 || t[i - 3] != 0xf5) continue;
        if (t[i] == 0xfe && t[i + 5] == 0xf7) sector = t[i + 1] == d->head && t[i + 4] == 2 ? t[i + 3] - 1 : -1;
        if (t[i] == 0xfb && sector >= 0 && sector < SECTORS_1581) {
            memcpy(d->data[d->head][side(d)][sector], t + i + 1, 512);
            states[sector] = 1; i += 512; sector = -1;
        }
    }
}

static void run_disk_chip(drive1581 *d)
{
    int kind = kind_of(d->wd_command);
    while (d->wd_next && d->time >= d->wd_next) {
        if (kind == TYPE_STEP) { d->wd_status = d->head ? 0 : AT_TRACK_0; d->wd_next = 0; return; }
        if (d->wd_position < 0) { d->wd_status = NOT_FOUND; d->wd_next = 0; return; }
        if (kind == TYPE_READ || kind == TYPE_HEADER) {
            if (d->wd_position == d->wd_length) {
                const uint8_t state = kind == TYPE_READ ? d->state[d->head][side(d)][d->wd_sector - 1] : 1;
                d->wd_status = (uint8_t)((d->wd_status & (LOST | WANTS_DATA)) | (state == 5 ? BAD_CHECKSUM : 0));
                d->wd_next = 0; return;
            }
            if (d->wd_status & WANTS_DATA) d->wd_status |= LOST;
            d->wd_data = d->wd_target[d->wd_position++]; d->wd_status |= WANTS_DATA;
            d->wd_next += BYTE_TIME * (d->wd_position == d->wd_length ? 3 : 1);
        } else {
            if (d->wd_position == d->wd_length) {
                if (kind == TYPE_FORMAT) read_formatted_track(d);
                d->wd_status &= LOST; d->wd_next = 0; return;
            }
            if (d->wd_status & WANTS_DATA) { d->wd_status |= LOST; d->wd_data = 0; }
            d->wd_target[d->wd_position++] = d->wd_data;
            if (d->wd_position < d->wd_length) d->wd_status |= WANTS_DATA;
            d->wd_next += BYTE_TIME * (d->wd_position == d->wd_length ? 3 : 1);
        }
    }
}

/* ---- wires ---- */
static bool atn_low(const drive1581 *d) { return d->host_wires & WIRE_ATN; }

uint8_t drive1581_wires(const drive1581 *d)
{
    uint8_t out = d->port_b & d->direction_b, wires = 0;
    bool acknowledge = (d->port_b | ~d->direction_b) & 0x10;
    if (d->held_in_reset) return 0;
    if (out & 0x02) wires |= WIRE_DATA;
    if (out & 0x08) wires |= WIRE_CLOCK;
    if (atn_low(d) == acknowledge) wires |= WIRE_DATA;       /* hardware ATN answer */
    return wires;
}

static void power_up_registers(drive1581 *d)
{
    d->port_a = d->port_b = d->direction_a = d->direction_b = d->flags = d->enabled = d->control_a = d->control_b = 0;
    d->timer_b_latch = 0xffff; d->timer_b = 0xffff; d->serial_countdown = 0;
    d->wd_status = 0; d->wd_next = 0; d->last_atn = atn_low(d);
}

void drive1581_set_host_wires(drive1581 *d, uint8_t wires)
{
    bool reset_now = wires & WIRE_RESET;
    d->host_wires = wires;
    if (reset_now && !d->held_in_reset) { d->held_in_reset = true; power_up_registers(d); }
    if (!reset_now && d->held_in_reset) { d->held_in_reset = false; d->resets++; power_up_registers(d); cpu6502_reset(&d->cpu); }
    if (atn_low(d) != d->last_atn) { d->last_atn = atn_low(d); if (d->last_atn) d->flags |= 0x10; }
}

/* ---- 8520 ---- */
static uint8_t chip_read(drive1581 *d, int reg)
{
    uint8_t pins, low;
    switch (reg) {
    case 0:
        pins = (uint8_t)(0x65 | (motor_on(d) && d->disk_inside ? 0 : 0x02) | ((d->device_number - 8) & 3) << 3 | (d->disk_inside ? 0x80 : 0));
        return (uint8_t)((d->port_a & d->direction_a) | (pins & ~d->direction_a));
    case 1:
        low = d->host_wires | drive1581_wires(d);
        pins = (uint8_t)(0x3a | (low & WIRE_DATA ? 1 : 0) | (low & WIRE_CLOCK ? 4 : 0) | (d->write_protected ? 0 : 0x40) | (low & WIRE_ATN ? 0x80 : 0));
        return (uint8_t)((d->port_b & d->direction_b) | (pins & ~d->direction_b));
    case 2: return d->direction_a;
    case 3: return d->direction_b;
    case 6: return (uint8_t)d->timer_b;
    case 7: return (uint8_t)(d->timer_b >> 8);
    case 13: { uint8_t f = (uint8_t)(d->flags | (d->flags & d->enabled ? 0x80 : 0)); d->flags = 0; return f; }
    case 14: return d->control_a;
    case 15: return d->control_b;
    default: return 0;
    }
}

static void chip_write(drive1581 *d, int reg, uint8_t value)
{
    switch (reg) {
    case 0: d->port_a = value; break;
    case 1: d->port_b = value; break;
    case 2: d->direction_a = value; break;
    case 3: d->direction_b = value; break;
    case 6: d->timer_b_latch = (uint16_t)((d->timer_b_latch & 0xff00) | value); break;
    case 7: d->timer_b_latch = (uint16_t)((d->timer_b_latch & 0xff) | value << 8); if (!(d->control_b & 1)) d->timer_b = d->timer_b_latch; break;
    case 12: if (d->control_a & 0x40) d->serial_countdown = 200; break;
    case 13: if (value & 0x80) d->enabled |= value & 0x1f; else d->enabled &= (uint8_t)~value; break;
    case 14: d->control_a = value & 0xef; break;
    case 15: d->control_b = value & 0xef; if (value & 0x10) d->timer_b = d->timer_b_latch; break;
    default: break;
    }
}

static void run_chip(drive1581 *d, int cycles)
{
    if (d->control_b & 1) {
        d->timer_b -= cycles;
        while (d->timer_b < 0) {
            d->flags |= 2; d->timer_b += d->timer_b_latch + 1;
            if (d->control_b & 8) { d->control_b &= 0xfe; d->timer_b = d->timer_b_latch; break; }
            if (!d->timer_b_latch) break;
        }
    }
    if (d->serial_countdown > 0 && (d->serial_countdown -= cycles) <= 0) d->flags |= 8;
}

/* ---- memory ---- */
static uint8_t drive_read(void *owner, uint16_t address)
{
    drive1581 *d = owner;
    if (address >= 0x8000) return d->rom[address & 0x7fff];
    if (address < 0x2000) return d->ram[address];
    if (address >= 0x6000) {
        run_disk_chip(d);
        switch (address & 3) {
        case 0: return d->wd_status;
        case 1: return d->wd_track;
        case 2: return d->wd_sector;
        default: d->wd_status &= (uint8_t)~WANTS_DATA; return d->wd_data;
        }
    }
    if (address >= 0x4000) return chip_read(d, address & 15);
    return (uint8_t)(address >> 8);                       /* nothing there */
}

static void drive_write(void *owner, uint16_t address, uint8_t value)
{
    drive1581 *d = owner;
    if (address < 0x2000) d->ram[address] = value;
    else if (address >= 0x8000 || address < 0x4000) return;
    else if (address < 0x6000) chip_write(d, address & 15, value);
    else {
        run_disk_chip(d);
        switch (address & 3) {
        case 0: start_command(d, value); break;
        case 1: d->wd_track = value; break;
        case 2: d->wd_sector = value; break;
        default: d->wd_data = value; d->wd_status &= (uint8_t)~WANTS_DATA; break;
        }
    }
}

void drive1581_run_until(drive1581 *d, uint64_t microseconds)
{
    while (d->time < 2 * microseconds) {
        uint64_t before = d->cpu.cycles;
        int elapsed;
        if (d->held_in_reset) { d->time = 2 * microseconds; return; }
        if (d->flags & d->enabled) cpu6502_irq(&d->cpu);
        cpu6502_step(&d->cpu);
        elapsed = (int)(d->cpu.cycles - before);
        d->time += (uint64_t)elapsed;
        if (d->port_a & d->direction_a & 0x40) d->light_time += (uint64_t)elapsed;
        run_chip(d, elapsed);
        run_disk_chip(d);
    }
}

bool drive1581_load_rom(drive1581 *d, const char *filename)
{
    FILE *file = fopen(filename, "rb");
    size_t got;
    if (!file) return false;
    got = fread(d->rom, 1, sizeof d->rom, file);
    fclose(file);
    return got == sizeof d->rom;
}

void drive1581_power_on(drive1581 *d, int device_number)
{
    d->cpu.owner = d; d->cpu.read = drive_read; d->cpu.write = drive_write;
    d->device_number = device_number; d->head = 21;
    power_up_registers(d);
    cpu6502_reset(&d->cpu);
}

void drive1581_insert_disk(drive1581 *d, const uint8_t *image, const uint8_t *errors)
{
    for (int block = 0; block < D81_SIZE / 256; block++) {
        int track = block / 40, sector = block % 20 / 2, where = block % 40 / 20;
        memcpy(d->data[track][where][sector] + 256 * (block & 1), image + 256 * block, 256);
        if (!d->state[track][where][sector]) d->state[track][where][sector] = 1;
        if (errors && errors[block] > 1) d->state[track][where][sector] = errors[block] == 2 ? 2 : 5;
    }
}

bool drive1581_save(const drive1581 *d, const char *filename)
{
    FILE *file = fopen(filename, "wb");
    bool good = file != NULL;
    for (int block = 0; good && block < D81_SIZE / 256; block++) {
        int track = block / 40, sector = block % 20 / 2, where = block % 40 / 20;
        good = d->state[track][where][sector] == 1 && fwrite(d->data[track][where][sector] + 256 * (block & 1), 1, 256, file) == 256;
    }
    if (file && fclose(file)) good = false;
    return good;
}
