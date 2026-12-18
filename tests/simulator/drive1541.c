/* ZoomBlaster test simulator: a Commodore 1541 or 1571 running its
 * real DOS ROM.
 *
 * Simulates the processor, both 6522 chips, the head stepper and a spinning
 * disk, closely enough for the original DOS and for uploaded fast-copy code.
 * Writing works byte by byte, which is enough for the DOS to format a disk.
 * Of the 1571, only what it needs for GCR disks is there: both heads, 2 MHz and
 * "byte ready" in port A. No MFM disks and no burst mode.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "drive1541.h"
#include "drive_ieee.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int sectors_on_track(int track) { return track < 18 ? 21 : track < 25 ? 19 : track < 31 ? 18 : 17; }
static int speed_zone(int track) { return track < 18 ? 3 : track < 25 ? 2 : track < 31 ? 1 : 0; }

/* ---- 6522 ---- */
static void via_raise(via6522 *via, uint8_t bit) { via->flags |= bit; }
static bool via_irq(const via6522 *via) { return via->flags & via->enabled & 0x7f; }

static void via_run(via6522 *via, int cycles)
{
    via->timer1 -= cycles;
    while (via->timer1 < -1) {
        if (via->timer1_armed) via_raise(via, 0x40);
        if (!(via->control_aux & 0x40)) via->timer1_armed = false;
        via->timer1 += via->timer1_latch + 2;
        if (via->timer1_latch == 0) break;
    }
    via->timer2 -= cycles;
    if (via->timer2 < 0 && via->timer2_armed) { via_raise(via, 0x20); via->timer2_armed = false; }
}

static uint8_t via_read(via6522 *via, int reg, uint8_t pins_a, uint8_t pins_b)
{
    switch (reg) {
    case 0: via->flags &= (uint8_t)~0x18; return (uint8_t)((via->port_b & via->direction_b) | (pins_b & ~via->direction_b));
    case 1: via->flags &= (uint8_t)~0x03; /* fall through */
    case 15: return (uint8_t)((via->port_a & via->direction_a) | (pins_a & ~via->direction_a));
    case 2: return via->direction_b;
    case 3: return via->direction_a;
    case 4: via->flags &= (uint8_t)~0x40; return (uint8_t)via->timer1;
    case 5: return (uint8_t)(via->timer1 >> 8);
    case 6: return (uint8_t)via->timer1_latch;
    case 7: return (uint8_t)(via->timer1_latch >> 8);
    case 8: via->flags &= (uint8_t)~0x20; return (uint8_t)via->timer2;
    case 9: return (uint8_t)(via->timer2 >> 8);
    case 11: return via->control_aux;
    case 12: return via->control_peripheral;
    case 13: return (uint8_t)(via->flags | (via_irq(via) ? 0x80 : 0));
    case 14: return via->enabled | 0x80;
    default: return 0;
    }
}

static void via_write(via6522 *via, int reg, uint8_t value)
{
    switch (reg) {
    case 0: via->port_b = value; via->flags &= (uint8_t)~0x18; break;
    case 1: via->flags &= (uint8_t)~0x03; /* fall through */
    case 15: via->port_a = value; break;
    case 2: via->direction_b = value; break;
    case 3: via->direction_a = value; break;
    case 4: case 6: via->timer1_latch = (uint16_t)((via->timer1_latch & 0xff00) | value); break;
    case 5: via->timer1_latch = (uint16_t)((via->timer1_latch & 0xff) | value << 8);
            via->timer1 = via->timer1_latch; via->timer1_armed = true; via->flags &= (uint8_t)~0x40; break;
    case 7: via->timer1_latch = (uint16_t)((via->timer1_latch & 0xff) | value << 8); via->flags &= (uint8_t)~0x40; break;
    case 8: via->timer2 = (via->timer2 & 0xff00) | value; break;
    case 9: via->timer2 = (via->timer2 & 0xff) | value << 8; via->timer2_armed = true; via->flags &= (uint8_t)~0x20; break;
    case 11: via->control_aux = value; break;
    case 12: via->control_peripheral = value; break;
    case 13: via->flags &= (uint8_t)~value; break;
    case 14: if (value & 0x80) via->enabled |= value & 0x7f; else via->enabled &= (uint8_t)~value; break;
    default: break;
    }
}

/* ---- bus ---- */
static bool atn_low(const drive1541 *d) { return d->host_wires & WIRE_ATN; }

uint8_t drive1541_wires(const drive1541 *d)
{
    uint8_t out = d->serial_via.port_b & d->serial_via.direction_b, wires = 0;
    bool atn_acknowledge = out & 0x10;
    if (d->held_in_reset) return 0;
    if (out & 0x02) wires |= WIRE_DATA;
    if (out & 0x08) wires |= WIRE_CLOCK;
    if (atn_low(d) != atn_acknowledge) wires |= WIRE_DATA;   /* hardware ATN answer */
    return wires;
}

static uint8_t serial_pins_b(const drive1541 *d)
{
    uint8_t low = d->host_wires | drive1541_wires(d);
    return (uint8_t)(0x1a | (low & WIRE_DATA ? 0x01 : 0) | (low & WIRE_CLOCK ? 0x04 : 0)
           | ((d->device_number - 8) & 3) << 5 | (low & WIRE_ATN ? 0x80 : 0));
}

static void power_up_registers(drive1541 *d)
{
    memset(&d->serial_via, 0, sizeof d->serial_via);
    memset(&d->disk_via, 0, sizeof d->disk_via);
    d->serial_via.timer1_latch = d->disk_via.timer1_latch = 0xffff;
    d->serial_via.timer1 = d->disk_via.timer1 = 0xffff;
    d->serial_via.timer2 = d->disk_via.timer2 = 0xffff;
    d->last_atn = atn_low(d);
}

void drive1541_set_host_wires(drive1541 *d, uint8_t wires)
{
    bool reset_now = wires & WIRE_RESET;
    d->host_wires = wires;
    if (reset_now && !d->held_in_reset) { d->held_in_reset = true; power_up_registers(d); }
    if (!reset_now && d->held_in_reset) { d->held_in_reset = false; d->resets++; power_up_registers(d); cpu6502_reset(&d->cpu); }
    if (atn_low(d) != d->last_atn) {
        d->last_atn = atn_low(d);
        /* CA1 sees ATN; the DOS selects the edge with control register bit 0 */
        if (d->last_atn == (bool)(d->serial_via.control_peripheral & 1)) via_raise(&d->serial_via, 0x02);
    }
}

/* ---- a 2031: IEEE-488 at $1800 ----
 * Port B: bit 0 ATN acknowledge (0 = the hardware answers ATN by itself),
 * 1 NRFD, 2 NDAC (1 = released), 3 EOI and 6 DAV (0 = pulled), 4 talk, 7 ATN
 * (1 = pulled). Port A is the data, inverted. While CA2 is low, bits 0 and 1
 * read the device number switches. */
uint8_t drive2031_lines(const drive1541 *d)
{
    uint8_t out = d->serial_via.port_b, dir = d->serial_via.direction_b, lines = 0;
    if (d->held_in_reset) return 0;
    if ((dir & 0x02) && !(out & 0x02)) lines |= IEEE_LINE_NRFD;
    if ((dir & 0x04) && !(out & 0x04)) lines |= IEEE_LINE_NDAC;
    if ((dir & 0x08) && !(out & 0x08)) lines |= IEEE_LINE_EOI;
    if ((dir & 0x40) && !(out & 0x40)) lines |= IEEE_LINE_DAV;
    if ((d->host_lines & IEEE_LINE_ATN) && !((dir & 1) && (out & 1))) lines |= IEEE_LINE_NDAC | IEEE_LINE_NRFD;
    return lines;
}

uint8_t drive2031_data(const drive1541 *d)
{
    if (d->held_in_reset || !(d->serial_via.direction_b & d->serial_via.port_b & 0x10)) return 0;
    return (uint8_t)(d->serial_via.direction_a & ~d->serial_via.port_a);
}

static uint8_t ieee_pins_b(const drive1541 *d)
{
    uint8_t low = d->host_lines | drive2031_lines(d), pins = 0x31;
    if (!(low & IEEE_LINE_NRFD)) pins |= 0x02;
    if (!(low & IEEE_LINE_NDAC)) pins |= 0x04;
    if (!(low & IEEE_LINE_EOI)) pins |= 0x08;
    if (!(low & IEEE_LINE_DAV)) pins |= 0x40;
    if (low & IEEE_LINE_ATN) pins |= 0x80;
    if ((d->serial_via.control_peripheral & 0x0e) == 0x0c) pins = (uint8_t)((pins & 0xfc) | ((d->device_number - 8) & 3));
    return pins;
}

void drive2031_set_host(drive1541 *d, uint8_t lines, uint8_t data)
{
    bool atn = lines & IEEE_LINE_ATN;
    d->host_lines = lines; d->host_data = data;
    if (atn != d->last_atn) {
        d->last_atn = atn;
        if (atn == (bool)(d->serial_via.control_peripheral & 1)) via_raise(&d->serial_via, 0x02);
    }
}

/* ---- memory ---- */
static uint8_t drive_read(void *owner, uint16_t address)
{
    drive1541 *d = owner;
    if (d->is_1571 && address >= 0x8000) return d->rom[address & 0x7fff];
    if (address >= 0xc000) return d->rom[address & 0x3fff];
    if (address < 0x0800) return d->ram[address];
    if ((address & 0xfc00) == 0x1800) {
        uint8_t pins_a = !d->is_1571 ? 0xff : (uint8_t)(0x7e | (d->byte_ready ? 0 : 0x80) | (d->half_track == 2 ? 0 : 1));
        if (d->is_2031) return via_read(&d->serial_via, address & 15, (uint8_t)~(d->host_data | drive2031_data(d)), ieee_pins_b(d));
        return via_read(&d->serial_via, address & 15, pins_a, serial_pins_b(d));
    }
    if ((address & 0xfc00) == 0x1c00) {
        uint8_t pins_b = (uint8_t)((d->write_protected ? 0 : 0x10) | (d->in_sync ? 0 : 0x80));
        if ((address & 15) == 1) d->byte_ready = false;
        return via_read(&d->disk_via, address & 15, d->data_latch, pins_b);
    }
    if (d->is_1571 && (address & 0xe000) == 0x2000) { d->disk_chip_busy = !d->disk_chip_busy; return d->disk_chip_busy ? 0x81 : 0x90; }
    if (d->is_1571 && (address & 0xc000) == 0x4000) return (address & 15) == 13 ? 0 : d->burst_chip[address & 15];
    return (uint8_t)(address >> 8);
}

static void drive_write(void *owner, uint16_t address, uint8_t value)
{
    drive1541 *d = owner;
    if (address < 0x0800) d->ram[address] = value;
    else if ((address & 0xfc00) == 0x1800) via_write(&d->serial_via, address & 15, value);
    else if ((address & 0xfc00) == 0x1c00) {
        int stepper;
        if ((address & 15) == 1) d->byte_ready = false;
        via_write(&d->disk_via, address & 15, value);
        stepper = d->disk_via.port_b & d->disk_via.direction_b & 3;
        if (stepper != d->last_stepper) {
            int move = (stepper - d->last_stepper) & 3;
            if (move == 1 && d->half_track < 83) d->half_track++;
            if (move == 3 && d->half_track > 2) d->half_track--;
            d->last_stepper = stepper;
        }
    } else if (d->is_1571 && (address & 0xc000) == 0x4000) d->burst_chip[address & 15] = value;
}

/* ---- disk ---- */
static uint8_t port_a_outputs(const drive1541 *d) { return d->is_1571 ? d->serial_via.port_a & d->serial_via.direction_a : 0; }

static void spin(drive1541 *d, int half_microseconds)
{
    int where = d->half_track + (port_a_outputs(d) & 0x04 ? 84 : 0);
    uint8_t motor_on = d->disk_via.port_b & 0x04, byte;
    uint8_t *track = d->track_data[where];
    size_t length = d->track_length[where];
    bool writing = (d->disk_via.control_peripheral & 0xe0) == 0xc0;
    if (!motor_on) return;
    d->byte_countdown -= half_microseconds;
    while (d->byte_countdown <= 0) {
        int zone = d->disk_via.port_b >> 5 & 3;
        d->byte_countdown += 64 - 4 * zone;
        if (track) {
            d->head_position = (d->head_position + 1) % length;
            if (writing) { track[d->head_position] = d->disk_via.port_a & d->disk_via.direction_a; d->bytes_written++; }
            byte = track[d->head_position];
        } else {
            byte = 0x55;                                  /* unformatted: no sync marks */
        }
        d->in_sync = !writing && byte == 0xff && d->previous_byte == 0xff;
        d->previous_byte = byte;
        if (!d->in_sync) {
            d->data_latch = byte;
            d->byte_ready = true;
            if ((d->disk_via.control_peripheral & 0x0e) == 0x0e) {
                /* At 2 MHz a 1571 uses port A for this. ROM 310654-03 leaves the
                 * signal on while it talks to the computer, and would take it for
                 * "this computer knows burst mode". A real 1571 with that ROM
                 * never did, in 350,000 bytes. */
                if (!(port_a_outputs(d) & 0x20)) cpu6502_set_overflow(&d->cpu);
                via_raise(&d->disk_via, 0x02);
            }
        }
    }
}

void drive1541_run_until(drive1541 *d, uint64_t cycle)
{
    while (d->cpu.cycles < cycle) {
        uint64_t before = d->cpu.cycles;
        if (d->held_in_reset) { d->cpu.cycles = cycle; return; }
        if (via_irq(&d->serial_via) || via_irq(&d->disk_via)) cpu6502_irq(&d->cpu);
        cpu6502_step(&d->cpu);
        int elapsed = (int)(d->cpu.cycles - before), half_microseconds = 2 * elapsed;
        if (port_a_outputs(d) & 0x20) {                   /* 2 MHz: twice as much in the same time */
            half_microseconds = elapsed;
            d->half_cycle = (uint8_t)(d->half_cycle + (elapsed & 1));
            d->cpu.cycles = before + (uint64_t)(elapsed / 2 + d->half_cycle / 2);
            d->half_cycle &= 1;
        }
        via_run(&d->serial_via, elapsed);
        via_run(&d->disk_via, elapsed);
        spin(d, half_microseconds);
    }
}

bool drive1541_load_rom(drive1541 *d, const char *filename)
{
    FILE *file = fopen(filename, "rb");
    size_t got;
    if (!file) return false;
    got = fread(d->rom, 1, sizeof d->rom, file);
    fclose(file);
    d->is_1571 = got == sizeof d->rom;
    return got == 16384 || d->is_1571;
}

void drive1541_power_on(drive1541 *d, int device_number)
{
    d->cpu.owner = d; d->cpu.read = drive_read; d->cpu.write = drive_write;
    d->device_number = device_number;
    d->half_track = 2 * 21;                              /* head left over track 21 */
    d->byte_countdown = 52;
    power_up_registers(d);
    cpu6502_reset(&d->cpu);
}

/* ---- turning a D64 into spinning GCR ---- */
static const uint8_t gcr_code[16] = {10, 11, 18, 19, 14, 15, 22, 23, 9, 25, 26, 27, 13, 29, 30, 21};

static void put_gcr(uint8_t **out, const uint8_t *in, int groups)
{
    while (groups--) {
        uint64_t bits = 0;
        for (int i = 0; i < 4; i++) bits = bits << 10 | (uint64_t)(gcr_code[in[i] >> 4] << 5 | gcr_code[in[i] & 15]);
        for (int i = 4; i >= 0; i--) *(*out)++ = (uint8_t)(bits >> (8 * i));
        in += 4;
    }
}

static void put_fill(uint8_t **out, uint8_t value, int count) { while (count--) *(*out)++ = value; }

void drive1541_insert_disk(drive1541 *d, const uint8_t *image, const uint8_t *errors, int sides)
{
    static const size_t zone_length[4] = {6250, 6666, 7142, 7692};
    uint8_t id1 = image[0x16500 + 0xa2], id2 = image[0x16500 + 0xa3];
    int block = 0;
    for (int numbered = 1; numbered <= 35 * sides; numbered++) {
        int track = (numbered - 1) % 35 + 1, where = track * 2 + (numbered > 35 ? 84 : 0);
        size_t length = zone_length[speed_zone(track)];
        int sectors = sectors_on_track(track), gap;
        uint8_t *buffer = malloc(length + 600), *out = buffer;
        bool no_sync_on_track = false;
        gap = (int)((length - (size_t)sectors * 354) / (size_t)sectors);
        for (int sector = 0; sector < sectors; sector++, block++) {
            uint8_t error = errors ? errors[block] : 1, header[8], data[260], sum = 0;
            const uint8_t *content = image + 256 * block;
            if (error == 3) no_sync_on_track = true;
            header[0] = error == 2 ? 0x00 : 0x08;                                   /* 20: header not found */
            header[2] = (uint8_t)sector; header[3] = (uint8_t)numbered;
            header[4] = (uint8_t)(error == 11 ? id2 ^ 0x55 : id2); header[5] = id1; /* 29: wrong disk ID */
            header[1] = (uint8_t)(header[2] ^ header[3] ^ header[4] ^ header[5]);
            if (error == 9) header[1] ^= 0xff;                                      /* 27: header checksum */
            header[6] = header[7] = 0x0f;
            data[0] = error == 4 ? 0x00 : 0x07;                                     /* 22: no data block */
            for (int i = 0; i < 256; i++) { data[i + 1] = content[i]; sum ^= content[i]; }
            data[257] = error == 5 ? (uint8_t)~sum : sum;                           /* 23: data checksum */
            data[258] = data[259] = 0;
            put_fill(&out, 0xff, 5); put_gcr(&out, header, 2); put_fill(&out, 0x55, 9);
            put_fill(&out, 0xff, 5); put_gcr(&out, data, 65); put_fill(&out, 0x55, gap);
        }
        put_fill(&out, 0x55, (int)(buffer + length - out));
        if (no_sync_on_track) memset(buffer, 0x55, length);                         /* 21: no sync */
        free(d->track_data[where]);
        d->track_data[where] = buffer;
        d->track_length[where] = length;
    }
}

static const size_t zone_track_length[4] = {6250, 6666, 7142, 7692};

void drive1541_insert_blank(drive1541 *d)
{
    for (int i = 0; i < 82; i++) {
        int track = i % 41 + 1, where = track * 2 + (i >= 41 ? 84 : 0);
        size_t length = zone_track_length[speed_zone(track)];
        free(d->track_data[where]);
        d->track_data[where] = malloc(length);
        memset(d->track_data[where], 0x55, length);
        d->track_length[where] = length;
    }
}

bool drive1541_save_raw(const drive1541 *d, const char *filename)
{
    FILE *file = fopen(filename, "wb");
    bool good = file != NULL;
    for (int i = 0; good && i < 168; i++) {
        uint32_t length = (uint32_t)d->track_length[i];
        good = fwrite(&length, 4, 1, file) == 1 && fwrite(d->track_data[i], 1, length, file) == length;
    }
    if (file && fclose(file)) good = false;
    return good;
}

bool drive1541_load_raw(drive1541 *d, const char *filename)
{
    FILE *file = fopen(filename, "rb");
    bool good = file != NULL;
    for (int i = 0; good && i < 168; i++) {
        uint32_t length = 0;
        good = fread(&length, 4, 1, file) == 1 && length < 20000;
        if (!good || !length) continue;
        d->track_data[i] = malloc(length); d->track_length[i] = length;
        good = fread(d->track_data[i], 1, length, file) == length;
    }
    if (file) fclose(file);
    return good;
}
