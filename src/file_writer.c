/* ZoomBlaster: putting files on a disk and deleting them.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "file_writer.h"
#include "drivecode_1541.h"
#include "log.h"
#include "relative.h"
#include "disk_transfer.h"
#include "directory.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The fast writer counts on channel 1, and on the DOS calling it 1 as well. */
enum { STANDARD_CHANNEL = 2, FAST_CHANNEL = 1, BLOCK = 254, FILE_EXISTS = 63 };
/* Deleting follows the file from sector to sector, which takes a while. */
enum { PATIENCE_DELETE_MS = 5 * 60 * 1000 };

int zb_blocks_needed(size_t size) { return size ? (int)((size + BLOCK - 1) / BLOCK) : 1; }

const char *zb_prepare_file_name(const char *typed, char *prepared)
{
    size_t length = strlen(typed);
    if (!length) return "is empty";
    if (length > ZB_NAME_LENGTH) return "is too long. It can have up to 16 characters";
    for (size_t i = 0; i <= length; i++) {
        char c = typed[i];
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);        /* the DOS's plain letters */
        if (c && (c < ' ' || c > '_' || strchr("\",:*?=", c))) return "has a character that cannot be used on a Commodore disk";
        prepared[i] = c;
    }
    return NULL;
}

bool zb_is_plain_name(const uint8_t *name, int length)
{
    for (int i = 0; i < length; i++) if (!name[i] || name[i] == 13 || strchr("\",:*?=", name[i])) return false;
    return length > 0;
}

zb_result zb_delete_file(zb_drive *drive, const uint8_t *name, int length, int *count)
{
    char command[4 + ZB_NAME_LENGTH] = { 'S', (char)('0' + drive->unit), ':' };
    zb_result result;
    int status;
    *count = 0;
    memcpy(command + 3, name, (size_t)length);
    result = zb_drive_command(drive, command, 3 + length);
    if (result != ZB_OK) return result;
    status = zb_drive_status(drive, PATIENCE_DELETE_MS);
    if (status < 0) return (zb_result)status;
    zb_log("delete: %s", drive->status_text);
    if (status >= 20) return ZB_DRIVE_ERROR;
    sscanf(drive->status_text, "%*d,%*[^,],%d", count);      /* 01, FILES SCRATCHED,02,00 */
    return ZB_OK;
}

zb_result zb_rename_file(zb_drive *drive, const uint8_t *old_name, int old_length, const char *name)
{
    char command[8 + 2 * ZB_NAME_LENGTH];
    int status, length = snprintf(command, sizeof command, "R%d:%s=%d:", drive->unit, name, drive->unit);
    zb_result result;
    memcpy(command + length, old_name, (size_t)old_length);
    result = zb_drive_command(drive, command, length + old_length);
    if (result != ZB_OK) return result;
    status = zb_drive_status(drive, ZB_PATIENCE_DISK_MS);
    if (status < 0) return (zb_result)status;
    zb_log("rename: %s", drive->status_text);
    return status >= 20 ? ZB_DRIVE_ERROR : ZB_OK;
}

/* ---- sending the file's contents ---- */
typedef struct sending { zb_drive *drive; int channel; const zb_new_file *file; zb_block_counter on_block; void *context; } sending;

static void count_block(const sending *s, size_t sent) { if (s->on_block) s->on_block(s->context, zb_blocks_needed(sent)); }

/* One block of 254 bytes to an IEEE-488 drive. The drive writes a block when it
 * gets the first byte of the next one, and is not quite ready again right after
 * that (see ZB_SETTLE_MS in drive.h). On a real SFD-1001, a $FF at that moment
 * made the rest of the file vanish, and the drive reported 00, OK. So the first
 * two bytes go one at a time, with a pause after each. The adapter always keeps
 * the last byte it was given until the next one comes: the first pause falls
 * before byte 0 is sent, the second one after. */
static zb_result send_ieee_block(zb_drive *drive, const uint8_t *data, int size)
{
    int at = 0;
    zb_result result = ZB_OK;
    for (; result == ZB_OK && at < 2 && at < size; at++) {
        result = zb_drive_send(drive, data + at, 1);
        if (result == ZB_OK) result = zb_drive_let_settle(drive);
    }
    return result == ZB_OK && at < size ? zb_drive_send(drive, data + at, size - at) : result;
}

/* Everything as one long message. ZB_DRIVE_SILENT: the drive stopped taking it. */
static zb_result send_standard(const sending *s)
{
    zb_result result = zb_drive_start_sending(s->drive, s->channel), ending;
    for (size_t at = 0; result == ZB_OK && at < s->file->size && !zb_cancel_requested; at += BLOCK) {
        size_t size = s->file->size - at < BLOCK ? s->file->size - at : BLOCK;
        result = s->drive->adapter->is_ieee488 ? send_ieee_block(s->drive, s->file->data + at, (int)size)
                                               : zb_drive_send(s->drive, s->file->data + at, (int)size);
        if (result == ZB_OK) count_block(s, at + size);
    }
    if (s->drive->adapter->needs_recovery) return result;
    ending = zb_drive_end_sending(s->drive);
    return result == ZB_OK ? ending : result;
}

/* Waits until the drive has written a block. Both sides tell each other that
 * they are still there, with the two wires of the serial bus. Returns 1, or 0
 * if the drive's program has ended with an error. */
static int fast_block_done(zb_adapter *adapter)
{
    int result = zb_bus_set_release(adapter, 0, ZB_WIRE_CLOCK), lines;
    if (result >= 0) result = zb_bus_wait(adapter, ZB_WIRE_DATA, false, ZB_PATIENCE_DISK_MS);
    if (result < 0) return result;
    lines = zb_bus_poll(adapter);
    if (lines < 0) return lines;
    if (!(lines & ZB_WIRE_CLOCK)) return 0;
    result = zb_bus_set_release(adapter, ZB_WIRE_DATA, 0);
    if (result >= 0) result = zb_bus_wait(adapter, ZB_WIRE_CLOCK, false, ZB_PATIENCE_SHORT_MS);
    if (result >= 0) result = zb_bus_set_release(adapter, ZB_WIRE_CLOCK, ZB_WIRE_DATA);
    return result < 0 ? result : 1;
}

/* A small program in the drive takes the bytes quickly and hands them to the
 * DOS, which has already opened the file. The programs are OpenCBM's: by Joe
 * Forster/STA, and by Michael Klein for moving the bytes. */
static zb_result start_fast_program(zb_drive *drive)
{
#define PROGRAM(name) drivecode_##name, sizeof drivecode_##name
    static const struct { const uint8_t *writer; size_t writer_size; const uint8_t *mover; size_t mover_size; } programs[3] = {
        { PROGRAM(filewrite1541), PROGRAM(s1w) }, { PROGRAM(filewrite1571), PROGRAM(s1w) }, { PROGRAM(filewrite1581), PROGRAM(s1w_1581) } };
#undef PROGRAM
    int which = drive->family == ZB_FAMILY_1581 ? 2 : drive->family == ZB_FAMILY_157X;
    zb_result result;
    if (drive->is_msd) {
        /* Our own, for the MSD: in its free memory, started with M-E */
        static const uint8_t start[5] = { 'M', '-', 'E', 0x6c, 0x4d };
        uint8_t buffers[18], page;
        bool used[10] = { false };
        int free_buffer = -1;
        /* It needs a buffer that no channel uses: the DOS keeps two for each
         * of its 9 channels, at $96 and $9F; $FF means none */
        result = zb_drive_read_memory(drive, 0x0096, buffers, (int)sizeof buffers);
        if (result != ZB_OK) return result;
        for (size_t i = 0; i < sizeof buffers; i++) if (buffers[i] != 0xff && (buffers[i] & 0x0f) < 10) used[buffers[i] & 0x0f] = true;
        for (int b = 9; b >= 0 && free_buffer < 0; b--) if (!used[b]) free_buffer = b;
        zb_log("MSD writer: buffer %d is free", free_buffer);
        if (free_buffer < 0) return ZB_DRIVE_ERROR;
        page = (uint8_t)(0x40 + free_buffer);
        result = zb_drive_write_memory(drive, 0x4d00, drivecode_s1_msd, (int)sizeof drivecode_s1_msd);
        if (result == ZB_OK) result = zb_drive_write_memory(drive, 0x4d6c, drivecode_filewritemsd, (int)sizeof drivecode_filewritemsd);
        if (result == ZB_OK) result = zb_drive_write_memory(drive, 0x4d6f, &page, 1);
        return result == ZB_OK ? zb_drive_command(drive, (const char *)start, 5) : result;
    }
    result = zb_drive_write_memory(drive, 0x0500, programs[which].writer, (int)programs[which].writer_size);
    if (result == ZB_OK) result = zb_drive_write_memory(drive, 0x0680, programs[which].mover, (int)programs[which].mover_size);
    return result == ZB_OK ? zb_drive_command(drive, "U4:", -1) : result;
}

static zb_result send_fast(const sending *s)
{
    zb_drive *drive = s->drive;
    zb_result result = start_fast_program(drive);
    int answer;
    bool last = false;
    if (result != ZB_OK) return result;
    answer = zb_bus_wait(drive->adapter, ZB_WIRE_DATA, true, ZB_PATIENCE_SHORT_MS);
    for (size_t at = 0; answer >= 0 && !last; at += BLOCK) {
        uint8_t message[1 + BLOCK];
        size_t size = s->file->size - at;
        /* After Ctrl+C, end the file early but properly; it is deleted next. */
        last = size <= BLOCK || zb_cancel_requested;
        if (size > BLOCK) size = BLOCK;
        message[0] = last ? (uint8_t)size : 255;
        memcpy(message + 1, s->file->data + at, size);
        answer = zb_fast_write(drive->adapter, message, (int)size + 1, ZB_PATIENCE_DISK_MS);
        if (answer >= 0) answer = fast_block_done(drive->adapter);
        if (answer == 0) { zb_log("the fast writer ended with an error"); return ZB_DRIVE_SILENT; }
        if (answer > 0) count_block(s, at + size);
    }
    return answer < 0 ? (zb_result)answer : ZB_OK;
}

/* One go at it. *made: something may be on the disk now. */
static zb_result write_once(zb_disk_transfer *t, sending *s, bool fast, bool *made)
{
    char command[4 + ZB_NAME_LENGTH + 8];
    zb_result result, sent;
    int status;
    *made = false;
    if (zb_cancel_requested) return ZB_CANCELLED;
    s->channel = fast ? FAST_CHANNEL : STANDARD_CHANNEL;
    snprintf(command, sizeof command, "%d:%s,%c,W", t->drive->unit, s->file->name, s->file->type);
    result = zb_drive_open(t->drive, s->channel, command);
    if (result != ZB_OK) return result;
    status = zb_drive_status(t->drive, ZB_PATIENCE_DISK_MS);
    if (status < 0) return (zb_result)status;
    if (status >= 20) { zb_log("open: %s", t->drive->status_text); return ZB_DRIVE_ERROR; }
    *made = true;
    if (fast && !t->drive->is_msd) {     /* the MSD's program finds the channel itself */
        /* With any other channel number inside the DOS, the fast writer would
         * write over something else, such as the directory. So make sure. */
        int table = t->drive->family == ZB_FAMILY_1581 ? 0x00a8 : 0x022b;
        int inside = zb_drive_read_memory_byte(t->drive, table + FAST_CHANNEL);
        if (inside < 0) return (zb_result)inside;
        if ((inside & 0x0f) != FAST_CHANNEL) { zb_log("the DOS uses channel %02x; writing at standard speed", inside); fast = false; }
    }
    sent = fast && s->file->size ? send_fast(s) : send_standard(s);
    if (t->drive->adapter->needs_recovery) return sent;
    /* If the drive refused something, it says why here. */
    if (sent != ZB_OK) status = zb_drive_status(t->drive, ZB_PATIENCE_DISK_MS);
    if (status >= 0 && status < 20) {
        result = zb_drive_close(t->drive, s->channel);
        if (result != ZB_OK) return result;
        status = zb_drive_status(t->drive, ZB_PATIENCE_DISK_MS);
    } else if (status >= 20) {
        char reason[sizeof t->drive->status_text];
        memcpy(reason, t->drive->status_text, sizeof reason);
        result = zb_drive_close(t->drive, s->channel);
        if (result == ZB_OK) { int after = zb_drive_status(t->drive, ZB_PATIENCE_DISK_MS); if (after < 0) result = (zb_result)after; }
        memcpy(t->drive->status_text, reason, sizeof reason);
        if (result != ZB_OK) return result;
    }
    zb_log("written: %s", t->drive->status_text);
    if (status < 0) return (zb_result)status;
    return status >= 20 ? ZB_DRIVE_ERROR : sent;
}

/* Takes a file away that was cut off. If the drive had closed it, the DOS can
 * delete it. If not, deleting would follow the file beyond its end and could
 * free sectors of other files; so then only its directory entry is cleared. */
static zb_result remove_remains(zb_disk_transfer *t, const char *name)
{
    zb_directory *directory = malloc(sizeof *directory);
    zb_directory_entry *entry = NULL;
    bool fast = t->allow_fast;
    int count = 0;
    zb_result result = directory ? zb_start_sectors(t) : ZB_OUT_OF_MEMORY;
    if (result == ZB_OK) result = zb_read_directory(t, directory);
    if (directory) result = zb_end_sectors(t, result);
    if (result == ZB_OK && (entry = zb_find_entry(directory, (const uint8_t *)name, (int)strlen(name))) != NULL) {
        if (entry->closed) result = zb_delete_file(t->drive, entry->name, entry->name_length, &count);
        else {
            zb_log("clearing the directory entry of an unfinished file at %d/%d", entry->at_track, entry->at_sector);
            t->data[256 * (size_t)zb_format_block(t->format, entry->at_track, entry->at_sector) + (size_t)entry->at_byte + 2] = 0;
            t->allow_fast = false;
            result = zb_write_one_sector(t, entry->at_track, entry->at_sector);
            t->allow_fast = fast;
            if (result == ZB_OK) {
                char command[4];
                snprintf(command, sizeof command, "I%d", t->drive->unit);      /* forget the old free space map */
                result = zb_drive_command(t->drive, command, -1);
                if (result == ZB_OK) { int status = zb_drive_status(t->drive, ZB_PATIENCE_DISK_MS); if (status < 0) result = (zb_result)status; }
            }
        }
    }
    zb_log("removing what was left of \"%s\": %s", name, entry ? zb_result_text(result) : "nothing there");
    free(directory);
    return result;
}

/* A REL file starts as two ordinary ones; see relative.c. */
static const char index_name[] = "ZOOMBLASTER TEMP";

static zb_result write_relative_once(zb_disk_transfer *t, const sending *whole, bool fast, bool *made)
{
    static const uint8_t filler[254 * 40] = { 0 };            /* for all 4133 blocks of an SFD-1001 disk 36 are enough */
    int super = zb_has_super_index(t->drive), status;
    /* The last block is only half full: the DOS handles that best. */
    zb_new_file index = { index_name, 'U', 0, filler, 0 };
    sending second = { t->drive, 0, &index, NULL, NULL }, records = *whole;
    zb_new_file shorter = *whole->file;
    bool made_too = false, differs;
    zb_result result;
    char command[4];
    if (super < 0) return (zb_result)super;
    /* If the last block is completely full, the DOS reserves one block more than
     * it uses. So leave out the last byte, and put it in when joining. */
    if (shorter.size % BLOCK == 0) shorter.size--;
    shorter.type = 'P'; shorter.record_length = 0;                       /* for now */
    records.file = &shorter;
    index.size = (size_t)zb_index_blocks(whole->file->size, super) * BLOCK - BLOCK / 2;
    result = write_once(t, &records, fast, made);
    if (result == ZB_OK && !zb_cancel_requested) result = write_once(t, &second, fast, &made_too);
    if (result == ZB_DRIVE_ERROR && atoi(t->drive->status_text) == FILE_EXISTS) {
        /* Left over from a time when the PC was switched off in the middle. */
        result = remove_remains(t, index_name);
        if (result == ZB_OK) result = write_once(t, &second, fast, &made_too);
    }
    if (result != ZB_OK || zb_cancel_requested) return result;
    result = zb_join_relative(t, whole->file, index_name, super, &differs);
    if (result != ZB_OK) return result;
    if (differs) { strcpy(t->drive->status_text, "00, OK, BUT WHAT IT WROTE IS NOT RIGHT"); return ZB_DRIVE_ERROR; }
    snprintf(command, sizeof command, "I%d", t->drive->unit);              /* forget the old directory */
    result = zb_drive_command(t->drive, command, -1);
    status = result == ZB_OK ? zb_drive_status(t->drive, ZB_PATIENCE_DISK_MS) : (int)result;
    return status < 0 ? (zb_result)status : ZB_OK;
}

static bool is_jam(zb_result result)
{ return result == ZB_TIMEOUT || result == ZB_STALLED || result == ZB_USB_ERROR || result == ZB_DRIVE_SILENT; }

/* The fast writers for the 1571 and 1581 use routines inside the drive's ROM.
 * They are in the same places in 310654-03, 310654-05 and 318047-01 (1571), and
 * in 318045-02 and JiffyDOS 6.01 (1581). Look before using them. */
static bool has_file_routines(zb_drive *drive)
{
    static const struct { uint16_t address; uint8_t bytes[8]; } routines[] = {           /* none may cross a page */
        { 0xc194, { 0xa9, 0x00, 0x8d, 0xf9, 0x02, 0xad, 0x6c, 0x02 } },    /* end a command */
        { 0xd599, { 0x20, 0xa6, 0xd5, 0xb0, 0xfb, 0x48, 0xa9, 0x00 } },    /* wait for a job */
        { 0xd5f8, { 0xa9, 0x00, 0x8d, 0x99, 0x02, 0x8d, 0x9a, 0x02 } },    /* try beside the track */
        { 0xdb23, { 0x20, 0xa5, 0xdb, 0x20, 0xf4, 0xee, 0x4c, 0x27 } },    /* close the file */
        { 0xdf93, { 0xa6, 0x82, 0xb5, 0xa7, 0x10, 0x02, 0xb5, 0xae } },    /* which buffer */
        { 0xe60a, { 0x4c, 0xb9, 0xa9, 0x8a, 0x0a, 0xaa, 0xb5, 0x06 } },    /* report an error */
        { 0xf11e, { 0x20, 0x3e, 0xde, 0xa9, 0x03, 0x85, 0x6f, 0xa9 } },    /* find a free sector */
        { 0x99bf, { 0x20, 0x72, 0x9a, 0x20, 0x15, 0xb5, 0x4c, 0x9e } },    /* 1581: close the file */
        { 0x9f11, { 0xa6, 0x50, 0xb5, 0xd1, 0x10, 0x02, 0xb5, 0xd8 } },    /* which buffer */
        { 0xb668, { 0x20, 0x7c, 0x9d, 0xa9, 0x03, 0x85, 0x40, 0xa9 } },    /* find a free sector */
    };
    bool is_1581 = drive->family == ZB_FAMILY_1581;
    uint8_t found[8];
    for (size_t i = is_1581 ? 7 : 0; i < (is_1581 ? sizeof routines / sizeof routines[0] : 7); i++) {
        if (zb_drive_read_memory(drive, routines[i].address, found, 8) == ZB_OK && !memcmp(found, routines[i].bytes, 8)) continue;
        zb_log("the ROM is different at %04x, so no fast file writing", routines[i].address);
        return false;
    }
    return true;
}

/* The MSD's fast file writer uses the routines that its ROM listens with: in
 * the same places in DOS 2.3, as in its listening loop at $F08F. */
static bool has_msd_routines(zb_drive *drive)
{
    static const struct { unsigned address; uint8_t bytes[8]; } routines[] = {
        { 0xf0a8, { 0x20, 0x38, 0xf0, 0x58, 0x20, 0x75, 0xd0, 0x4c } },    /* listening: take a byte, put it in */
        { 0xd1c1, { 0xa5, 0x58, 0xc9, 0x13, 0x90, 0x02, 0x29, 0x0f } },    /* find the channel */
        { 0xd075, { 0xa5, 0x59, 0x29, 0x8f, 0xc9, 0x0f, 0xb0, 0x19 } },    /* put the byte in */
    };
    uint8_t found[8];
    for (size_t i = 0; i < sizeof routines / sizeof routines[0]; i++) {
        if (zb_drive_read_memory(drive, routines[i].address, found, 8) == ZB_OK && !memcmp(found, routines[i].bytes, 8)) continue;
        zb_log("the ROM is different at %04x, so no fast file writing", routines[i].address);
        return false;
    }
    return true;
}

static bool can_write_fast(zb_disk_transfer *t)
{
    zb_drive *drive = t->drive;
    if (!t->allow_fast || drive->adapter->is_ieee488) return false;
    if (drive->family == ZB_FAMILY_1541) return true;
    if (drive->is_msd) {
        if (!drive->file_programs_fit) drive->file_programs_fit = has_msd_routines(drive) ? 1 : -1;
        return drive->file_programs_fit > 0;
    }
    if (drive->family != ZB_FAMILY_1581 && (drive->family != ZB_FAMILY_157X || !zb_has_fast_1571(t))) return false;
    if (!drive->file_programs_fit) drive->file_programs_fit = has_file_routines(drive) ? 1 : -1;
    return drive->file_programs_fit > 0;
}

static bool is_jam(zb_result result);

/* ---- the MSD on IEEE-488: ZoomBlaster writes the file's sectors itself ----
 * Its DOS writes one sector at a time, at its own pace. So here ZoomBlaster
 * does the DOS's work: it picks free sectors the way a 1541 does, writes the
 * file there with the fast writer, and only then writes the BAM (18/0) and the
 * directory entry. If anything goes wrong before that, the disk is as it was. */
enum { DIRECTORY_TRACK = 18, BAM_TRACKS = 35, DATA_INTERLEAVE = 10, DIRECTORY_INTERLEAVE = 3 };

typedef struct sector_plan {
    uint8_t *bam;
    int sectors_on[BAM_TRACKS + 1];
} sector_plan;

static uint8_t *sector_at(zb_disk_transfer *t, int track, int sector)
{ return t->data + 256 * (size_t)zb_format_block(t->format, track, sector); }

static bool is_free(const sector_plan *p, int track, int sector)
{ return (p->bam[4 * track + 1 + sector / 8] >> (sector % 8)) & 1; }

static void take(sector_plan *p, int track, int sector)
{
    p->bam[4 * track + 1 + sector / 8] &= (uint8_t)~(1u << (sector % 8));
    p->bam[4 * track]--;
}

/* From SECTOR + INTERLEAVE on, round the track, the first free one; -1 if none. */
static int free_sector_after(const sector_plan *p, int track, int sector, int interleave)
{
    int count = p->sectors_on[track];
    if (!p->bam[4 * track]) return -1;
    for (int i = 0, at = (sector + interleave) % count; i < count; i++, at = (at + 1) % count)
        if (is_free(p, track, at)) return at;
    return -1;
}

/* Like a 1541: the first block on the track nearest the directory, then on
 * along that side, away from the directory; when that side is full, the other. */
static bool next_free(sector_plan *p, int *track, int *sector)
{
    int found;
    if (*track) {
        if ((found = free_sector_after(p, *track, *sector, DATA_INTERLEAVE)) >= 0) { *sector = found; return true; }
        int step = *track < DIRECTORY_TRACK ? -1 : 1;
        for (int at = *track + step; at >= 1 && at <= BAM_TRACKS; at += step)
            if ((found = free_sector_after(p, at, *sector, DATA_INTERLEAVE)) >= 0) { *track = at; *sector = found; return true; }
    }
    for (int distance = 1; distance < BAM_TRACKS; distance++) {
        int below = DIRECTORY_TRACK - distance, above = DIRECTORY_TRACK + distance;
        if (below >= 1 && (found = free_sector_after(p, below, 0, 0)) >= 0) { *track = below; *sector = found; return true; }
        if (above <= BAM_TRACKS && (found = free_sector_after(p, above, 0, 0)) >= 0) { *track = above; *sector = found; return true; }
    }
    return false;
}

static zb_result write_by_sectors(zb_disk_transfer *t, const zb_new_file *file, zb_block_counter on_block, void *context, bool *handled)
{
    /* *handled: it did the job, or failed in a way that the DOS cannot mend. */
    static const uint8_t types[] = { ['S'] = ZB_TYPE_SEQ, ['P'] = ZB_TYPE_PRG, ['U'] = ZB_TYPE_USR };
    int blocks = zb_blocks_needed(file->size), free_blocks = 0, directory_sectors = 0, entry_track = 0, entry_sector = 0, entry_at = -1;
    int last_directory = DIRECTORY_TRACK, last_directory_sector = 1, name_length = (int)strlen(file->name);
    uint8_t (*places)[2] = NULL, track_18_places[3][2];
    int track_18_count = 0;
    sector_plan plan;
    zb_result result;
    *handled = false;
    if (!zb_streams_single_sectors(t) || file->record_length || !file->size || strcmp(t->format->extension, "d64")) return ZB_OK;
    if (file->type != 'S' && file->type != 'P' && file->type != 'U') return ZB_OK;
    for (int track = 1; track <= BAM_TRACKS; track++) plan.sectors_on[track] = zb_format_sectors(t->format, track);

    result = zb_start_sectors(t);
    if (result == ZB_OK) result = zb_need_sector(t, DIRECTORY_TRACK, 0);
    plan.bam = sector_at(t, DIRECTORY_TRACK, 0);
    if (result == ZB_OK && (t->codes[zb_format_block(t->format, DIRECTORY_TRACK, 0)] != ZB_SECTOR_OK || plan.bam[0] != DIRECTORY_TRACK || plan.bam[2] != 0x41)) {
        zb_log("the BAM is not the usual kind; the DOS writes this file");
        zb_end_sectors(t, ZB_OK);
        return ZB_OK;
    }
    /* The directory: a free entry, and no file with this name. */
    for (int track = DIRECTORY_TRACK, sector = 1; result == ZB_OK && track == DIRECTORY_TRACK && sector < plan.sectors_on[DIRECTORY_TRACK]; ) {
        const uint8_t *data;
        if (++directory_sectors > plan.sectors_on[DIRECTORY_TRACK]) { result = ZB_DRIVE_ERROR; strcpy(t->drive->status_text, "71,DIR ERROR"); break; }
        result = zb_need_sector(t, track, sector);
        if (result != ZB_OK) break;
        if (t->codes[zb_format_block(t->format, track, sector)] != ZB_SECTOR_OK) { result = ZB_DRIVE_ERROR; strcpy(t->drive->status_text, "20,READ ERROR"); break; }
        data = sector_at(t, track, sector);
        for (int i = 0; i < 8; i++) {
            const uint8_t *entry = data + 32 * i;
            int length = ZB_NAME_LENGTH;
            if (!entry[2]) { if (entry_at < 0) { entry_track = track; entry_sector = sector; entry_at = 32 * i; } continue; }
            while (length && entry[5 + length - 1] == 0xa0) length--;
            if (length == name_length && !memcmp(entry + 5, file->name, (size_t)length)) {
                strcpy(t->drive->status_text, "63,FILE EXISTS,00,00");
                zb_end_sectors(t, ZB_OK);
                *handled = true;
                return ZB_DRIVE_ERROR;
            }
        }
        last_directory = track; last_directory_sector = sector;
        track = data[0]; sector = data[1];
    }
    result = zb_end_sectors(t, result);
    if (result != ZB_OK) { *handled = true; return result; }

    for (int track = 1; track <= BAM_TRACKS; track++) if (track != DIRECTORY_TRACK) free_blocks += plan.bam[4 * track];
    if (free_blocks < blocks) { strcpy(t->drive->status_text, "72,DISK FULL,00,00"); *handled = true; return ZB_DRIVE_ERROR; }
    if (entry_at < 0) {                                   /* one more directory sector */
        int sector = free_sector_after(&plan, DIRECTORY_TRACK, last_directory_sector, DIRECTORY_INTERLEAVE);
        uint8_t *last = sector_at(t, last_directory, last_directory_sector), *added;
        if (sector < 0) { strcpy(t->drive->status_text, "72,DISK FULL,00,00"); *handled = true; return ZB_DRIVE_ERROR; }
        take(&plan, DIRECTORY_TRACK, sector);
        added = sector_at(t, DIRECTORY_TRACK, sector);
        memset(added, 0, 256); added[1] = 0xff;
        last[0] = DIRECTORY_TRACK; last[1] = (uint8_t)sector;
        track_18_places[track_18_count][0] = DIRECTORY_TRACK; track_18_places[track_18_count++][1] = (uint8_t)last_directory_sector;
        entry_track = DIRECTORY_TRACK; entry_sector = sector; entry_at = 0;
    }

    /* The file's sectors, chained */
    places = malloc((size_t)blocks * sizeof *places);
    if (!places) return ZB_OUT_OF_MEMORY;
    for (int i = 0, track = 0, sector = 0; i < blocks; i++) {
        next_free(&plan, &track, &sector);
        take(&plan, track, sector);
        places[i][0] = (uint8_t)track; places[i][1] = (uint8_t)sector;
    }
    for (int i = 0; i < blocks; i++) {
        uint8_t *sector = sector_at(t, places[i][0], places[i][1]);
        size_t from = (size_t)i * BLOCK, size = file->size - from < BLOCK ? file->size - from : BLOCK;
        memset(sector, 0, 256);
        if (i + 1 < blocks) { sector[0] = places[i + 1][0]; sector[1] = places[i + 1][1]; }
        else { sector[0] = 0; sector[1] = (uint8_t)(size + 1); }
        memcpy(sector + 2, file->data + from, size);
    }
    zb_log("writing \"%s\" with the fast writer: %d blocks from %d/%d, its entry at %d/%d", file->name, blocks, places[0][0], places[0][1], entry_track, entry_sector);
    *handled = true;
    result = zb_write_sectors(t, (const uint8_t (*)[2])places, blocks, NULL, NULL);
    if (result == ZB_OK && on_block) on_block(context, blocks);
    /* Stuck before the BAM and directory: the disk is as it was, so the DOS
     * can try after the reset. */
    if (is_jam(result)) *handled = false;

    /* Only now that the file is there, the BAM and the directory may name it. */
    if (result == ZB_OK && !zb_cancel_requested) {
        uint8_t *entry = sector_at(t, entry_track, entry_sector) + entry_at;
        memset(entry + 2, 0, 30);
        entry[2] = (uint8_t)(0x80 | types[(unsigned char)file->type]);
        entry[3] = places[0][0]; entry[4] = places[0][1];
        memset(entry + 5, 0xa0, ZB_NAME_LENGTH);
        memcpy(entry + 5, file->name, (size_t)name_length);
        entry[30] = (uint8_t)blocks; entry[31] = (uint8_t)(blocks >> 8);
        track_18_places[track_18_count][0] = DIRECTORY_TRACK; track_18_places[track_18_count++][1] = 0;
        if (entry_track != last_directory || entry_sector != last_directory_sector || track_18_count == 1) {
            track_18_places[track_18_count][0] = (uint8_t)entry_track; track_18_places[track_18_count++][1] = (uint8_t)entry_sector;
        }
        result = zb_write_sectors(t, (const uint8_t (*)[2])track_18_places, track_18_count, NULL, NULL);
    }
    free(places);
    return result;
}

zb_result zb_write_file(zb_disk_transfer *t, const zb_new_file *file, zb_block_counter on_block, void *context)
{
    sending s = { t->drive, 0, file, on_block, context };
    bool fast = can_write_fast(t), made = false;
    char reason[sizeof t->drive->status_text];
    zb_result result = ZB_OK;
    /* Cutting off the drive in the middle would leave half a file, so Ctrl+C
     * takes effect between two blocks. */
    zb_cancel_postponed = true;
    for (int attempt = 0; attempt < 3; attempt++) {
        zb_result cleaned = ZB_OK;
        bool by_sectors = false;
        if (attempt == 0) {
            result = write_by_sectors(t, file, on_block, context, &by_sectors);
            /* It never leaves half a file in the directory. */
            if (by_sectors) { if (result == ZB_OK && zb_cancel_requested) result = ZB_CANCELLED; break; }
        }
        if (attempt || !is_jam(result))
            result = file->record_length ? write_relative_once(t, &s, fast, &made) : write_once(t, &s, fast, &made);
        if (result == ZB_OK && zb_cancel_requested) result = ZB_CANCELLED;
        if (result == ZB_OK) break;
        zb_log("writing \"%s\" ended: %s", file->name, zb_result_text(result));
        memcpy(reason, t->drive->status_text, sizeof reason);
        if (is_jam(result)) {
            t->jams++;
            if (t->on_notice) t->on_notice(t, "The drive stopped answering. Resetting it and starting this file again.");
            cleaned = zb_adapter_recover(t->drive->adapter, "the drive stopped answering");
            if (cleaned == ZB_OK) cleaned = zb_drive_wait_until_ready(t->drive, 15000);
        }
        if (cleaned == ZB_OK && made) {
            cleaned = remove_remains(t, file->name);
            if (cleaned == ZB_OK && file->record_length) cleaned = remove_remains(t, index_name);
        }
        memcpy(t->drive->status_text, reason, sizeof reason);
        if (cleaned != ZB_OK || !is_jam(result)) {
            if (cleaned != ZB_OK && t->on_notice) t->on_notice(t, "What was written of this file could not be removed. Delete it before you use the disk.");
            break;
        }
        if (attempt == 1) fast = false;
    }
    zb_cancel_postponed = false;
    return result;
}
