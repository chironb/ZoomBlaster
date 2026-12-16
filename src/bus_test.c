/* ZoomBlaster: does everything sent to a drive arrive as it was sent?
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "bus_test.h"
#include "log.h"
#include <stdio.h>
#include <string.h>

enum { CHANNEL = 2, TIMES = 20 };
typedef struct score { int right, refused, changed; } score;

static void make_data(uint8_t *data, int first_byte)
{
    for (int i = 1; i < 256; i++) data[i] = (uint8_t)(i * 13 + first_byte * 7 + (i >> 3));
    data[0] = (uint8_t)first_byte;
}

/* Before a sector was read into it, the 1541 gives out only one byte of such a
 * buffer at a time. So look at a few places that show a lost, shifted or
 * changed byte. */
static zb_result count(zb_drive *drive, const uint8_t *data, int accepted, score *s)
{
    static const int places[] = { 0, 1, 2, 127, 254, 255 };
    if (accepted < 0) return (zb_result)accepted;
    if (!accepted) { s->refused++; return ZB_OK; }
    for (size_t i = 0; i < sizeof places / sizeof places[0]; i++) {
        uint8_t back;
        char command[16];
        zb_result result;
        snprintf(command, sizeof command, "B-P:%d %d", CHANNEL, places[i]);
        result = zb_drive_command(drive, command, -1);
        if (result == ZB_OK) result = zb_drive_read_channel(drive, CHANNEL, &back, 1);
        if (result != ZB_OK) return result;
        if (back == data[places[i]]) continue;
        zb_log("CHANGED: first byte %02x; byte %d came back as %02x, not %02x", data[0], places[i], back, data[places[i]]);
        s->changed++;
        return ZB_OK;
    }
    s->right++;
    return ZB_OK;
}

static void print_score(const char *what, const score *s)
{
    char line[120];
    snprintf(line, sizeof line, "  %-34s %3d right, %3d refused, %3d changed", what, s->right, s->refused, s->changed);
    puts(line); fflush(stdout);
    zb_log("RESULT:%s", line);
}

zb_result zb_bus_test(zb_drive *drive, bool *all_good)
{
    static const int suspects[] = { 0x3f, 0x5f }, pauses[] = { 0, 1, 3, 10, 30 };
    uint8_t data[256];
    char what[60];
    zb_result result = zb_drive_open(drive, CHANNEL, "#");
    score every = { 0 }, normal = { 0 };
    int status;

    *all_good = false;
    if (result == ZB_OK && (status = zb_drive_status(drive, ZB_PATIENCE_SHORT_MS)) != 0) {
        if (status > 0) fprintf(stderr, "The drive says: %s\n", drive->status_text);
        return status > 0 ? ZB_DRIVE_ERROR : (zb_result)status;
    }
    puts("Every possible first byte, sent once:"); fflush(stdout);
    for (int first = 0; first < 256 && result == ZB_OK; first++) {
        score one = { 0 };
        make_data(data, first);
        result = count(drive, data, zb_drive_offer_block(drive, CHANNEL, data, false, 0), &one);
        if (one.refused || one.changed) {
            printf("  First byte %02X: %s\n", first, one.refused ? "refused" : "changed on the way"); fflush(stdout);
            zb_log("RESULT: first byte %02x %s", first, one.refused ? "refused" : "changed");
        }
        every.right += one.right; every.refused += one.refused; every.changed += one.changed;
    }
    if (result == ZB_OK) print_score("All 256 together:", &every);
    for (int k = 0; k < 2 && result == ZB_OK; k++) {
        make_data(data, suspects[k]);
        printf("First byte %02X, sent %d times each way:\n", suspects[k], TIMES); fflush(stdout);
        for (int way = 0; way <= 5 && result == ZB_OK; way++) {
            score s = { 0 };
            for (int i = 0; i < TIMES && result == ZB_OK; i++)
                result = count(drive, data, zb_drive_offer_block(drive, CHANNEL, data, way == 5, way == 5 ? 0 : pauses[way]), &s);
            if (way == 5) snprintf(what, sizeof what, "The roundabout way:");
            else snprintf(what, sizeof what, "After a pause of %d ms:", pauses[way]);
            if (result == ZB_OK) print_score(what, &s);
        }
    }
    /* And now the way that writing a disk does it, with all its tricks. */
    for (int first = 0; first < 256 && result == ZB_OK; first++) {
        make_data(data, first);
        result = zb_drive_fill_buffer(drive, CHANNEL, data);
        result = count(drive, data, result == ZB_OK ? 1 : (int)result, &normal);
    }
    if (result == ZB_OK) {
        puts("Every first byte, the way ZoomBlaster writes disks:");
        print_score("All 256 together:", &normal);
        *all_good = normal.right == 256;
        result = zb_drive_close(drive, CHANNEL);
    }
    return result;
}
