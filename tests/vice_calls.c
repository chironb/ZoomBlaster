/* Does what VICE 3.10 does with opencbm.dll (its src/serial/realdevice.c): one
 * byte at a time, in the order in which a C64's KERNAL would ask for them.
 *   load NAME FILE | save NAME FILE | command TEXT | status | pieces NAME FILE N
 *   record NAME LENGTH NUMBER: like PRINT#15,"P"... and then GET#2 for each byte
 *   sector T S FILE | nothing                (device from VICE_DEVICE, usually 8)
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void *CBM_FILE;
int cbm_driver_open(CBM_FILE *, int); void cbm_driver_close(CBM_FILE); const char *cbm_get_driver_name(int);
int cbm_listen(CBM_FILE, unsigned char, unsigned char); int cbm_talk(CBM_FILE, unsigned char, unsigned char);
int cbm_open(CBM_FILE, unsigned char, unsigned char, const void *, size_t); int cbm_close(CBM_FILE, unsigned char, unsigned char);
int cbm_raw_read(CBM_FILE, void *, size_t); int cbm_raw_write(CBM_FILE, const void *, size_t);
int cbm_unlisten(CBM_FILE); int cbm_untalk(CBM_FILE); int cbm_get_eoi(CBM_FILE); int cbm_reset(CBM_FILE);

_Bool simulator_light(void);
static CBM_FILE drive;
static unsigned char device;
static int state;                       /* the KERNAL's ST: $40 last byte, $02 nothing came, $80 nobody there */

static void write_byte(uint8_t data) { if (cbm_raw_write(drive, &data, 1) != 1) state |= 0x83; }
static uint8_t read_byte(void) { uint8_t data; state = cbm_raw_read(drive, &data, 1) == 1 ? 0 : 2; if (cbm_get_eoi(drive)) state |= 0x40; return data; }
static void open_file(int channel, const char *name) { state = 0; cbm_open(drive, device, (unsigned char)channel, NULL, 0); while (*name) write_byte((uint8_t)*name++); cbm_unlisten(drive); }
static void show_status(void)
{
    cbm_talk(drive, device, 15);
    do { uint8_t c = read_byte(); if (!(state & 2) && c != 13) putchar(c); } while (!state);
    cbm_untalk(drive); putchar('\n');
}
static void command(const char *text) { cbm_listen(drive, device, 15); while (*text) write_byte((uint8_t)*text++); cbm_unlisten(drive); }

int main(int count, char **words)
{
    const char *number = getenv("VICE_DEVICE");
    device = (unsigned char)(number ? atoi(number) : 8);
    if (cbm_driver_open(&drive, 0) || !drive) { printf("cannot open %s\n", cbm_get_driver_name(0)); return 3; }
    cbm_reset(drive);                   /* as when the emulator starts */
    for (int i = 1; i < count; i++) {
        if (!strcmp(words[i], "command")) { state = 0; command(words[++i]); if (state) puts("DEVICE NOT PRESENT"); }
        else if (!strcmp(words[i], "status")) show_status();
        else if (!strcmp(words[i], "load") || !strcmp(words[i], "pieces")) {
            int in_pieces = words[i][0] == 'p', piece, got = 0;
            FILE *file;
            open_file(in_pieces ? 2 : 0, words[++i]);
            file = fopen(words[++i], "wb");
            piece = in_pieces ? atoi(words[++i]) : 0;
            if (state & 0x80) { puts("DEVICE NOT PRESENT"); fclose(file); continue; }
            cbm_talk(drive, device, in_pieces ? 2 : 0);
            for (;;) {
                uint8_t data = read_byte();
                if (state & 2) { puts(got ? "LOAD ERROR" : "FILE NOT FOUND"); break; }
                fputc(data, file); got++;
                if (state) break;
                /* like GET# in BASIC: let go, and ask about something else in between */
                if (piece && got % piece == 0) { cbm_untalk(drive); if (got % (piece * 8) == 0) show_status(); cbm_talk(drive, device, 2); }
            }
            /* VICE 3.10 was seen to leave this out after LOAD */
            if (in_pieces) cbm_untalk(drive);
            cbm_close(drive, device, in_pieces ? 2 : 0);
            fclose(file); printf("%d bytes\n", got);
        } else if (!strcmp(words[i], "save")) {
            FILE *file; int c;
            open_file(1, words[++i]); file = fopen(words[++i], "rb");
            if (state & 0x80) { puts("DEVICE NOT PRESENT"); fclose(file); continue; }
            state = 0; cbm_listen(drive, device, 1);
            while ((c = fgetc(file)) != EOF) write_byte((uint8_t)c);
            cbm_unlisten(drive); cbm_close(drive, device, 1); fclose(file);
            puts(state ? "SAVE ERROR" : "saved");
        } else if (!strcmp(words[i], "sector")) {
            char text[40]; FILE *file;
            open_file(2, "#");
            snprintf(text, sizeof text, "U1:2 0 %s %s", words[i + 1], words[i + 2]); i += 2;
            command(text); show_status(); command("B-P:2 0");
            file = fopen(words[++i], "wb"); cbm_talk(drive, device, 2);
            /* stop after 100 bytes, go back to the start, and read all of it */
            for (int k = 0; k < 100; k++) read_byte();
            cbm_untalk(drive); command("B-P:2 0"); cbm_talk(drive, device, 2);
            do { uint8_t data = read_byte(); if (!(state & 2)) fputc(data, file); } while (!state);
            cbm_untalk(drive); cbm_close(drive, device, 2); fclose(file);
        } else if (!strcmp(words[i], "record")) {
            const char *name = words[++i];
            int length = atoi(words[++i]), record = atoi(words[++i]);
            state = 0; cbm_open(drive, device, 2, NULL, 0);
            while (*name) write_byte((uint8_t)*name++);
            write_byte(','); write_byte('L'); write_byte(','); write_byte((uint8_t)length); cbm_unlisten(drive);
            cbm_listen(drive, device, 15);
            write_byte('P'); write_byte(98); write_byte((uint8_t)record); write_byte((uint8_t)(record >> 8)); write_byte(1); write_byte(13);
            cbm_unlisten(drive);
            for (int k = 1; k < length; k++) { cbm_talk(drive, device, 2); putchar(read_byte()); cbm_untalk(drive); }
            putchar('\n'); cbm_close(drive, device, 2); show_status();
        } else if (!strcmp(words[i], "light")) puts(simulator_light() ? "light on" : "light off");
        else if (!strcmp(words[i], "talk")) { cbm_talk(drive, device, 15); read_byte(); }
        else if (!strcmp(words[i], "reset")) cbm_reset(drive);
    }
    cbm_driver_close(drive);
    return 0;
}
