/* ZoomBlaster: talking to one drive in its own language, Commodore DOS.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ZB_DRIVE_H
#define ZB_DRIVE_H
#include "adapter.h"

typedef enum zb_drive_family {
    ZB_FAMILY_UNKNOWN,
    ZB_FAMILY_1541,       /* 1540, 1541, 1541C, 1541-II and replacement ROMs */
    ZB_FAMILY_157X,
    ZB_FAMILY_1581,
    ZB_FAMILY_2031,
    ZB_FAMILY_2040,       /* 2040 and 3040 with DOS 1 */
    ZB_FAMILY_4040,
    ZB_FAMILY_8050,
    ZB_FAMILY_8250        /* 8250 and SFD-1001 */
} zb_drive_family;

typedef struct zb_drive {
    zb_adapter *adapter;
    int device;                    /* 8 to 30: which box on the bus */
    int unit;                      /* 0 or 1: which slot, in dual drives */
    zb_drive_family family;
    char model[64];
    bool is_msd;                   /* MSD SD-1 or SD-2 */
    bool memory_byte_by_byte;      /* on IEEE-488 it stops between bytes (the MSD): M-R one byte at a time */
    bool stops_mid_answer;         /* the MSD on IEEE-488: its DOS may stop talking after a byte, and repeat it when asked again */
    int units, sides;              /* drives in the box, sides it uses; 0: not known */
    unsigned rom_signature;
    char greeting[40];             /* how its DOS introduces itself, "" if not known */
    char controller_rom[96];       /* version of the second processor's ROM, "" if not known */
    int file_programs_fit;         /* 1571 and 1581, writing files: the same */
    int fast_programs_fit;         /* 1571, 8050, 4040: 1 yes, -1 no, 0 not looked at yet */
    char status_text[64];          /* what the drive said last */
} zb_drive;

/* How long a drive may reasonably take. A healthy 1541 was measured (in the
 * simulator, with its real DOS) to say nothing for up to 21 seconds while it
 * tries again and again to find one missing sector on track 35. */
enum { ZB_PATIENCE_SHORT_MS = 5000, ZB_PATIENCE_DISK_MS = 30000 };
/* A 1581 that was just switched on looks for a program on its disk first. With
 * an unformatted disk, a real one said nothing for more than seven seconds. */
enum { ZB_PATIENCE_START_MS = 15000 };

void zb_drive_init(zb_drive *drive, zb_adapter *adapter, int device, int unit);
bool zb_drive_is_present(zb_drive *drive, zb_result *result);

/* Sends a command on channel 15. A length of -1 means "up to the zero byte". */
zb_result zb_drive_command(zb_drive *drive, const void *command, int length);
/* Reads the error channel: returns the DOS error number or a negative zb_result. */
int zb_drive_status(zb_drive *drive, int timeout_ms);
zb_result zb_drive_open(zb_drive *drive, int channel, const char *name);
/* The same for a name that may hold any byte. */
zb_result zb_drive_open_bytes(zb_drive *drive, int channel, const uint8_t *name, int length);
zb_result zb_drive_close(zb_drive *drive, int channel);
zb_result zb_drive_read_channel(zb_drive *drive, int channel, uint8_t *data, int length);

/* Some IEEE-488 drives are not quite ready for data right after they have been
 * addressed. Measured on an SFD-1001: among the first five bytes, those with
 * their six lowest bits set ($3F, $7F, $BF, $FF) may get lost or changed, and
 * $3F, which is also the bus command "unlisten", makes the drive hang up. A
 * short pause prevents all of that. */
enum { ZB_SETTLE_MS = 15, ZB_REST_MS = 5 };

/* Fills the buffer behind a "#" channel with 256 bytes. */
zb_result zb_drive_fill_buffer(zb_drive *drive, int channel, const uint8_t *data);

/* One try at that. Returns 1 if the drive took the data, 0 if it hung up, or a
 * negative zb_result. */
int zb_drive_offer_block(zb_drive *drive, int channel, const uint8_t *data, int pause_ms);

/* For sending more than fits in one go: start, send any number of times, end. */
zb_result zb_drive_start_sending(zb_drive *drive, int channel);
zb_result zb_drive_send(zb_drive *drive, const uint8_t *data, int length);
zb_result zb_drive_end_sending(zb_drive *drive);
/* IEEE-488 only: waits until the drive is ready to take more. A drive that has
 * just been busy needs the same short pause as one that was just addressed. */
zb_result zb_drive_let_settle(zb_drive *drive);

/* Reads until the drive says that was all, or the space is full. Returns how
 * many bytes came, or a negative zb_result. */
int zb_drive_read_text(zb_drive *drive, int channel, uint8_t *data, int size);
/* 1: the disk is write protected, 0: it is not, or this drive cannot tell us. */
int zb_drive_is_write_protected(zb_drive *drive);
/* One byte of the drive's memory, or a negative zb_result. */
int zb_drive_read_memory_byte(zb_drive *drive, unsigned address);
zb_result zb_drive_read_memory(zb_drive *drive, unsigned address, uint8_t *data, int length);
zb_result zb_drive_write_memory(zb_drive *drive, unsigned address, const uint8_t *data, int length);

/* Waits for a drive to come back after a reset. */
zb_result zb_drive_wait_until_ready(zb_drive *drive, int timeout_ms);
#endif
