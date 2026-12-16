/* ZoomBlaster: the shapes of Commodore disks and their image files.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "disk_format.h"
#include <ctype.h>
#include <string.h>

static const zb_disk_format formats[] = {
    { "d64", "1541 disk, 35 tracks", 35, 35, { {17, 21}, {24, 19}, {30, 18}, {35, 17} } },
    { "d71", "1571 disk, both sides", 70, 35, { {17, 21}, {24, 19}, {30, 18}, {35, 17} } },
    { "d81", "1581 disk", 80, 80, { {80, 40} } },
    { "d80", "8050 disk", 77, 77, { {39, 29}, {53, 27}, {64, 25}, {77, 23} } },
    { "d82", "SFD-1001 or 8250 disk, both sides", 154, 77, { {39, 29}, {53, 27}, {64, 25}, {77, 23} } },
    { "d67", "2040 or 3040 disk (DOS 1)", 35, 35, { {17, 21}, {24, 20}, {30, 18}, {35, 17} } },
};
enum { FORMAT_COUNT = sizeof formats / sizeof formats[0] };

static const zb_disk_format *find(const char *extension)
{
    for (int i = 0; i < FORMAT_COUNT; i++) {
        const char *a = extension, *b = formats[i].extension;
        while (*a && tolower((unsigned char)*a) == *b) { a++; b++; }
        if (!*a && !*b) return &formats[i];
    }
    return NULL;
}

const zb_disk_format *zb_format_from_filename(const char *filename)
{
    const char *dot = strrchr(filename, '.');
    return dot ? find(dot + 1) : NULL;
}

const zb_disk_format *zb_format_usual_for(zb_drive_family family)
{
    switch (family) {
    case ZB_FAMILY_1581: return find("d81");
    case ZB_FAMILY_2040: return find("d67");
    case ZB_FAMILY_8050: return find("d80");
    case ZB_FAMILY_8250: return find("d82");
    default: return find("d64");
    }
}

int zb_format_title_offset(const zb_disk_format *format, int *id_offset)
{
    int block, name;
    if (!strcmp(format->extension, "d81")) { block = zb_format_block(format, 40, 0); name = 4; *id_offset = 22; }
    else if (!strcmp(format->extension, "d80") || !strcmp(format->extension, "d82")) { block = zb_format_block(format, 39, 0); name = 6; *id_offset = 24; }
    else { block = zb_format_block(format, 18, 0); name = 0x90; *id_offset = 0xa2; }
    *id_offset += 256 * block;
    return 256 * block + name;
}

bool zb_format_fits_drive(const zb_disk_format *format, zb_drive_family family)
{
    const char *e = format->extension;
    switch (family) {
    case ZB_FAMILY_UNKNOWN: return true;
    case ZB_FAMILY_157X: return !strcmp(e, "d64") || !strcmp(e, "d71");
    case ZB_FAMILY_8250: return !strcmp(e, "d80") || !strcmp(e, "d82");
    default: return format == zb_format_usual_for(family);
    }
}

int zb_format_sectors(const zb_disk_format *format, int track)
{
    int on_side = (track - 1) % format->tracks_per_side + 1;
    for (int i = 0; i < 4 && format->zones[i].last_track; i++)
        if (on_side <= format->zones[i].last_track) return format->zones[i].sectors;
    return 0;
}

int zb_format_block(const zb_disk_format *format, int track, int sector)
{
    int block = sector;
    for (int t = 1; t < track; t++) block += zb_format_sectors(format, t);
    return block;
}

int zb_format_blocks(const zb_disk_format *format) { return zb_format_block(format, format->tracks + 1, 0); }

/* DOS error numbers on the left, error map values on the right. */
static const struct { int dos, code; const char *meaning; } errors[] = {
    {  0, 1, "fine" }, { 20, 2, "sector header not found" }, { 21, 3, "no disk, or this track is not formatted" },
    { 22, 4, "data block missing" }, { 23, 5, "data is damaged (checksum)" }, { 24, 6, "data is damaged (decoding)" },
    { 25, 7, "write did not verify" }, { 26, 8, "disk is write protected" }, { 27, 9, "sector header is damaged (checksum)" },
    { 28, 10, "data block too long" }, { 29, 11, "sector belongs to another disk (ID mismatch)" },
    { 74, 15, "drive not ready" },
};

int zb_error_code_from_dos(int dos_error)
{
    for (size_t i = 0; i < sizeof errors / sizeof errors[0]; i++) if (errors[i].dos == dos_error) return errors[i].code;
    return dos_error < 20 ? ZB_SECTOR_OK : ZB_SECTOR_NOT_READY;
}

int zb_dos_error_from_code(int code)
{
    for (size_t i = 0; i < sizeof errors / sizeof errors[0]; i++) if (errors[i].code == code) return errors[i].dos;
    return 74;
}

const char *zb_dos_error_meaning(int dos_error)
{
    for (size_t i = 0; i < sizeof errors / sizeof errors[0]; i++) if (errors[i].dos == dos_error) return errors[i].meaning;
    return "read error";
}
