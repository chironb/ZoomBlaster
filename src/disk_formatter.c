/* ZoomBlaster: preparing a disk for use, with the drive's own DOS.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "disk_formatter.h"
#include "log.h"
#include <stdio.h>
#include <string.h>

/* A 1541 takes about a minute and a half, an SFD-1001 about two and a half,
 * and says nothing meanwhile. Being impatient would ruin the disk. */
enum { PATIENCE_FULL_MS = 10 * 60 * 1000, PATIENCE_QUICK_MS = 90 * 1000 };

const char *zb_prepare_disk_text(const char *typed, char *prepared, int size)
{
    int length = (int)strlen(typed);
    if (!length) return "is empty";
    if (length >= size) return "is too long";
    for (int i = 0; i <= length; i++) {
        char c = typed[i];
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);        /* the DOS's plain letters */
        if (c && (c < ' ' || c > ']' || c == '\\' || strchr(",:;\"*?=@$", c)))
            return "may only have letters, digits, spaces and simple signs such as - . + / !";
        prepared[i] = c;
    }
    return NULL;
}

void zb_disk_text(char *to, const uint8_t *from, int length)
{
    for (int i = 0; i < length; i++) {
        uint8_t c = from[i];
        if (c == 0xa0) c = ' ';
        if (c >= 0xc1 && c <= 0xda) c = (uint8_t)(c - 0x80 + 32);       /* shifted letters */
        to[i] = (char)(c >= 32 && c < 127 ? c : '?');
    }
    to[length] = 0;
    while (length > 0 && to[length - 1] == ' ') to[--length] = 0;
}

/* The directory as a BASIC program: 2 bytes address, then for each line 2
 * bytes link, 2 bytes number, text and a zero. The first line is the title. */
static zb_result read_listing(zb_drive *drive, uint8_t *listing, int wanted, int *length)
{
    char name[4];
    int got, status;
    zb_result result;
    snprintf(name, sizeof name, "$%d", drive->unit);
    result = zb_drive_open(drive, 0, name);
    if (result != ZB_OK) return result;
    status = zb_drive_status(drive, ZB_PATIENCE_DISK_MS);
    if (status < 0) return (zb_result)status;
    if (status >= 20) { zb_log("directory: %s", drive->status_text); zb_drive_close(drive, 0); return ZB_DRIVE_ERROR; }
    got = zb_drive_read_text(drive, 0, listing, wanted);
    if (got < 0) return (zb_result)got;
    result = zb_drive_close(drive, 0);
    if (result != ZB_OK) return result;
    *length = got;
    return ZB_OK;
}

zb_result zb_read_disk_title(zb_drive *drive, zb_disk_title *title, bool with_free_space)
{ return zb_list_disk(drive, title, with_free_space, NULL, NULL); }

zb_result zb_list_disk(zb_drive *drive, zb_disk_title *title, bool whole, void (*on_line)(void *context, int blocks, const uint8_t *text, int length), void *context)
{
    uint8_t listing[16384] = { 0 };             /* a 1581 may have 296 files, at 32 bytes each */
    int got;
    zb_result result;

    memset(title, 0, sizeof *title);
    title->blocks_free = -1;
    result = read_listing(drive, listing, whole ? (int)sizeof listing - 1 : 32, &got);
    if (result != ZB_OK) return result;
    if (got < 28 || listing[6] != 0x12 || listing[7] != '"') { zb_log("that is not a directory"); return ZB_DRIVE_SILENT; }
    zb_disk_text(title->name, listing + 8, 16);
    zb_disk_text(title->id, listing + 26, 2);
    if (whole) {
        int at = 2, line = 2, number = 0;
        while (at + 4 < got && (listing[at] || listing[at + 1])) {
            /* Each line is known to be a file once another one follows it. */
            if (number++ > 1 && on_line) on_line(context, listing[line + 2] | listing[line + 3] << 8, listing + line + 4, (int)strlen((char *)listing + line + 4));
            line = at;
            at += 4;
            while (at < got && listing[at]) at++;
            at++;
        }
        if (line > 2) title->blocks_free = listing[line + 2] | listing[line + 3] << 8;
    }
    zb_log("disk \"%s\", ID \"%s\", %d blocks free", title->name, title->id, title->blocks_free);
    return ZB_OK;
}

zb_result zb_forget_unreadable_disk(zb_drive *drive)
{
    static const uint8_t forget = 0;
    zb_result result;
    if (drive->family == ZB_FAMILY_1541 || drive->family == ZB_FAMILY_157X)
        return zb_drive_write_memory(drive, 0x00ff, &forget, 1);    /* "no usable disk in drive 0" */
    /* A 1581 formats any disk without this. Starting afresh would make it look
     * for a program on the unreadable disk first, which can take very long. */
    if (drive->family == ZB_FAMILY_1581) return ZB_OK;
    /* The other drives were not studied for this, so let them start afresh. */
    result = zb_drive_command(drive, "UJ", -1);
    if (result != ZB_OK) return result;
    drive->adapter->transport->sleep_ms(drive->adapter->transport, 2000);
    return zb_drive_wait_until_ready(drive, 20000);
}

zb_result zb_format_disk(zb_drive *drive, const char *name, const char *id, int sides, int *dos_error)
{
    char command[40];
    zb_result result;
    int status;

    *dos_error = 0;
    if (drive->family == ZB_FAMILY_157X && id) {
        result = zb_drive_command(drive, sides == 2 ? "U0>M1" : "U0>M0", -1);
        if (result != ZB_OK) return result;
    }
    snprintf(command, sizeof command, id ? "N%d:%s,%s" : "N%d:%s", drive->unit, name, id);
    result = zb_drive_command(drive, command, -1);
    if (result != ZB_OK) return result;
    /* From here on the drive is busy. Asking for its status simply waits. */
    status = zb_drive_status(drive, id ? PATIENCE_FULL_MS : PATIENCE_QUICK_MS);
    if (status < 0) return (zb_result)status;
    zb_log("format: %s", drive->status_text);
    *dos_error = status;
    return status < 20 ? ZB_OK : ZB_DRIVE_ERROR;
}
