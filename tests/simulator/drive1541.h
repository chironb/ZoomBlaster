/* ZoomBlaster test simulator: a Commodore 1541 or 1571 running its
 * real DOS ROM.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ZB_DRIVE1541_H
#define ZB_DRIVE1541_H
#include "cpu6502.h"
#include <stdbool.h>
#include <stddef.h>

/* Bus wires. A set bit means "somebody is pulling this wire low". */
enum { WIRE_DATA = 1, WIRE_CLOCK = 2, WIRE_ATN = 4, WIRE_RESET = 8 };

typedef struct via6522 {
    uint8_t port_b, port_a, direction_b, direction_a, control_aux, control_peripheral, flags, enabled;
    uint16_t timer1_latch;
    int32_t timer1, timer2;
    bool timer1_armed, timer2_armed;
} via6522;

typedef struct drive1541 {
    cpu6502 cpu;
    uint8_t ram[2048], rom[32768];
    bool is_1571;                /* two heads, 2 MHz, and more ROM */
    bool is_2031;                /* the same disk side, but IEEE-488 at $1800 */
    uint8_t host_lines, host_data;   /* IEEE-488, as in drive_ieee.h: a set bit is pulled low */
    uint8_t burst_chip[16], half_cycle;
    bool byte_ready, disk_chip_busy;
    via6522 serial_via, disk_via;
    int device_number;
    uint8_t host_wires;          /* wires pulled low by everyone else */
    bool last_atn;
    uint8_t *track_data[168];    /* GCR bytes, indexed by half track (2 = track 1); the second side follows the first */
    size_t track_length[168];
    int half_track, last_stepper;
    size_t head_position;
    int byte_countdown;
    uint8_t previous_byte, data_latch;
    bool in_sync;
    bool held_in_reset;
    uint64_t resets;
    bool write_protected;
    uint64_t bytes_written;
} drive1541;

/* A 32 KB ROM makes it a 1571. */
bool drive1541_load_rom(drive1541 *drive, const char *filename);
void drive1541_power_on(drive1541 *drive, int device_number);
/* error_codes may be NULL; otherwise one D64-style error byte per sector. */
void drive1541_insert_disk(drive1541 *drive, const uint8_t *image, const uint8_t *error_codes, int sides);
/* The raw disk, as it lies under the head: every track with its length. */
bool drive1541_save_raw(const drive1541 *drive, const char *filename);
bool drive1541_load_raw(drive1541 *drive, const char *filename);
void drive1541_insert_blank(drive1541 *drive);
void drive1541_run_until(drive1541 *drive, uint64_t cycle);
void drive1541_set_host_wires(drive1541 *drive, uint8_t wires);
uint8_t drive1541_wires(const drive1541 *drive);
/* A 2031: the IEEE-488 lines and data it pulls low, and what everyone else pulls. */
void drive2031_set_host(drive1541 *drive, uint8_t lines, uint8_t data);
uint8_t drive2031_lines(const drive1541 *drive);
uint8_t drive2031_data(const drive1541 *drive);
#endif
