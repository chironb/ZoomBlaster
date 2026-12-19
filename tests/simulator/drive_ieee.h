/* ZoomBlaster test simulator: an IEEE-488 drive (8050, 8250 or SFD-1001).
 * The bus wiring is simulated exactly; the DOS behind it is a small imitation
 * that knows only the commands ZoomBlaster uses.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ZB_DRIVE_IEEE_H
#define ZB_DRIVE_IEEE_H
#include "cpu6502.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A set bit means "pulled low". */
enum { IEEE_LINE_NDAC = 1, IEEE_LINE_NRFD = 2, IEEE_LINE_ATN = 4, IEEE_LINE_IFC = 8, IEEE_LINE_DAV = 16, IEEE_LINE_EOI = 32 };

typedef struct drive_ieee {
    int device_number, drives, sides;
    /* An MSD SD-1 or SD-2 instead: 1541 disks, the bus on the ports of its
     * 6511Q, the job queue at $4C00. msd_race_percent: how often its DOS
     * stops talking after a byte (see drivecode/msdbus.inc). */
    bool msd;
    unsigned msd_race_percent;
    uint64_t msd_decode_us, msd_irq_at_us;    uint16_t rom_magic;            /* interrupt vector at $FFFE; $FF40 is filler, as on the real drives */
    uint32_t dos_checksums[2], controller_checksum;   /* of the ROMs it pretends to have */
    size_t controller_rom_size;
    uint8_t memory[65536], controller_rom[2048], controller_page_0[512];
    cpu6502 cpu;
    uint64_t job_done_us; uint8_t job_answer; bool controller_crashes;
    uint8_t *image[2];
    const uint8_t *errors[2];
    /* what the drive puts on the bus */
    uint8_t lines, data;
    /* what it sees */
    uint8_t host_lines, host_data;
    uint64_t now_us, busy_until_us, next_step_us;
    bool listening, talking, frozen;
    int channel, accept_state, talk_state;
    bool secondary_expected, opening;
    /* A real SFD-1001 is shaky just after ATN: see ZB_SETTLE_MS in src/drive.h. */
    uint64_t attention_ended_us;   /* or since it was busy with a file */
    unsigned shaky_percent, dice;
    uint8_t command[64], open_name[64];
    size_t command_length, open_length;
    uint8_t status[256];
    size_t status_length, status_position;
    bool status_is_memory;
    uint8_t buffer[256];
    size_t buffer_position;
    bool blank, write_protected, one_byte_only;
    uint8_t listing[262144];
    size_t listing_length;
    uint64_t job_delay_us;         /* time the DOS needs before it starts looking for a sector */
    int last_track;
    /* a file being written */
    uint8_t *entry, file_block[254];
    int file_channel, reading_channel;
    int entry_drive, file_track, file_sector, file_count, file_blocks;
    bool used[4166], file_full, file_deaf;
    uint64_t blocks_read, freeze_at_block;
    /* A program started with M-E that works the bus itself runs in step with
     * the simulated time, and the disk controller does the jobs it queues. */
    bool odd_dos;                  /* without what the fast reader needs */
    bool touched_bus, live_pending, live;
    uint64_t live_clock_us, live_programs;
    int controller_slot, controller_track[2];
    uint64_t controller_done_us, controller_free_us;
    uint8_t controller_answer;
    uint64_t controller_jobs;
} drive_ieee;

/* Once, before power on: fills the ROMs with something that has those checksums. */
void drive_ieee_make_roms(drive_ieee *drive);
void drive_ieee_power_on(drive_ieee *drive);
void drive_ieee_run(drive_ieee *drive, uint64_t now_us, uint8_t host_lines, uint8_t host_data);
#endif
