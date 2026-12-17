/* ZoomBlaster test simulator: a Commodore 1581 running its real DOS ROM.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ZB_DRIVE1581_H
#define ZB_DRIVE1581_H
#include "cpu6502.h"
#include "drive1541.h"

enum { D81_SIZE = 819200, SIDE_TRACKS_1581 = 80, SECTORS_1581 = 10 };

typedef struct drive1581 {
    cpu6502 cpu;
    uint64_t time;                          /* in half microseconds, as the processor counts */
    uint8_t ram[8192], rom[32768];
    int device_number;
    uint8_t host_wires;
    bool last_atn, held_in_reset, write_protected, disk_inside;
    uint64_t resets, light_time;            /* how long the activity light was on */
    /* 8520 */
    uint8_t port_a, port_b, direction_a, direction_b, flags, enabled, control_a, control_b;
    uint16_t timer_b_latch;
    int32_t timer_b, serial_countdown;
    /* WD1772 */
    uint8_t wd_status, wd_track, wd_sector, wd_data, wd_command;
    int head;                               /* where the head really is */
    uint64_t wd_next;                       /* when the next thing happens */
    int wd_position, wd_length;             /* bytes of a transfer */
    uint8_t *wd_target, wd_header[6], written_track[6400];
    /* the disk */
    uint8_t data[SIDE_TRACKS_1581][2][SECTORS_1581][512];
    uint8_t state[SIDE_TRACKS_1581][2][SECTORS_1581];    /* 0: no such sector, 1: good, 2: no header, 5: checksum */
} drive1581;

bool drive1581_load_rom(drive1581 *drive, const char *filename);
void drive1581_power_on(drive1581 *drive, int device_number);
/* Codes are those of error maps, one per block of 256 bytes. */
void drive1581_insert_disk(drive1581 *drive, const uint8_t *image, const uint8_t *errors);
bool drive1581_save(const drive1581 *drive, const char *filename);
void drive1581_run_until(drive1581 *drive, uint64_t microseconds);
void drive1581_set_host_wires(drive1581 *drive, uint8_t wires);
uint8_t drive1581_wires(const drive1581 *drive);
#endif
