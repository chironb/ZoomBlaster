/* ZoomBlaster test simulator: the ZoomFloppy's chip, its USB port, the wires
 * and the passage of time. See simulator.h for the settings.
 *
 * The original firmware runs as a coroutine. Every time it touches a pin, the
 * USB port or the watchdog, or asks for a delay, the simulated clock advances
 * and the drive runs up to the same moment.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "simulator.h"
#include "drive1541.h"
#include "drive1581.h"
#include "drive_ieee.h"
#include "sim_avr.h"
#include "transport.h"
#include <stdio.h>
#include <stdlib.h>
#include <ucontext.h>

#define TICKS_PER_US 16                  /* the chip runs at 16 MHz */
#define PACKET_SIZE 32
#define ACCESS_TICKS 4                   /* rough cost of one register access */

enum { EP_CONTROL = 0, EP_IN = 3, EP_OUT = 4 };

typedef struct endpoint {
    uint8_t packet[2][PACKET_SIZE];
    int length[2], waiting;              /* packets waiting in the double buffer */
    int position;                        /* OUT: read position; IN: fill level */
    uint8_t filling[PACKET_SIZE];
    bool stalled;
} endpoint;

typedef struct host_transfer {
    bool active;
    uint8_t *data;
    int length, done, result;
    uint64_t next_packet;
} host_transfer;

static uint64_t clock_ticks, return_to_host_at;
static uint8_t port_value[3], port_direction[3];
static uint64_t last_watchdog;
static bool interrupts_on = true, in_interrupt, control_pending, control_done, control_accepted;
static uint8_t control_reply[64];
static int control_reply_length;
static endpoint endpoints[8];
static uint8_t selected_endpoint;
static host_transfer transfer_in, transfer_out;
static bool adapter_gone;
static ucontext_t host_context, firmware_context;
static bool running_firmware;

static drive1541 simulated_1541;
static drive1541 another_1541;                 /* ZB_SIM_ANOTHER: its device number */
static bool has_another;
static drive1581 simulated_1581;
static drive_ieee ieee_drive;
static enum { DRIVE_NONE, DRIVE_1541, DRIVE_1581, DRIVE_IEEE, DRIVE_2031 } drive_kind;
static uint64_t freeze_at, dead_at, cancel_at, unplug_at;
static bool frozen, dead;
static uint64_t resets_when_frozen;

volatile uint16_t OCR1A;
volatile uint8_t TCCR1B, TIFR1;
USB_Request_Header_t USB_ControlRequest;
volatile uint8_t USB_DeviceState;
int firmware_main(void);

static void fail(const char *message) { fprintf(stderr, "simulator: %s\n", message); exit(98); }

/* ---- wires ---- */
static bool output_high(int port, int bit) { return port_value[port] & port_direction[port] & (1 << bit); }
static bool output_low(int port, int bit) { return (port_direction[port] & (1 << bit)) && !(port_value[port] & (1 << bit)); }

static uint8_t adapter_iec_wires(void)
{   /* through inverting drivers: a 1 pulls the wire low */
    return (uint8_t)((output_high(SIM_PORT_D, 3) ? WIRE_DATA : 0) | (output_high(SIM_PORT_D, 0) ? WIRE_CLOCK : 0)
        | (output_high(SIM_PORT_C, 7) ? WIRE_ATN : 0) | (output_high(SIM_PORT_D, 6) ? WIRE_RESET : 0));
}

static uint8_t adapter_ieee_lines(void)
{
    return (uint8_t)((output_high(SIM_PORT_D, 3) ? IEEE_LINE_NDAC : 0) | (output_high(SIM_PORT_D, 0) ? IEEE_LINE_NRFD : 0)
        | (output_high(SIM_PORT_C, 7) ? IEEE_LINE_ATN : 0) | (output_high(SIM_PORT_D, 6) ? IEEE_LINE_IFC : 0)
        | (output_low(SIM_PORT_C, 4) ? IEEE_LINE_DAV : 0) | (output_low(SIM_PORT_C, 5) ? IEEE_LINE_EOI : 0));
}

static uint8_t adapter_ieee_data(void) { return (uint8_t)(port_direction[SIM_PORT_B] & ~port_value[SIM_PORT_B]); }
static bool is_ieee(void) { return drive_kind == DRIVE_IEEE || drive_kind == DRIVE_2031; }
static uint8_t drive_ieee_lines(void) { return drive_kind == DRIVE_2031 ? (frozen || dead ? IEEE_LINE_NDAC | IEEE_LINE_NRFD : drive2031_lines(&simulated_1541)) : ieee_drive.lines; }
static uint8_t drive_ieee_data(void) { return drive_kind == DRIVE_2031 ? (frozen || dead ? 0 : drive2031_data(&simulated_1541)) : ieee_drive.data; }

static void run_drive(void)
{
    uint64_t now_us = clock_ticks / TICKS_PER_US;
    if (dead_at && now_us >= dead_at) dead = true;
    if (drive_kind == DRIVE_1541) {
        if (freeze_at && now_us >= freeze_at) { frozen = true; freeze_at = 0; resets_when_frozen = simulated_1541.resets; }
        drive1541_set_host_wires(&simulated_1541, adapter_iec_wires() | (has_another ? drive1541_wires(&another_1541) : 0));
        if (frozen && simulated_1541.resets != resets_when_frozen) frozen = false;
        if (frozen || dead) simulated_1541.cpu.cycles = now_us;     /* processor stopped */
        else drive1541_run_until(&simulated_1541, now_us);
        if (has_another) {
            drive1541_set_host_wires(&another_1541, adapter_iec_wires() | drive1541_wires(&simulated_1541));
            drive1541_run_until(&another_1541, now_us);
        }
    } else if (drive_kind == DRIVE_2031) {
        if (freeze_at && now_us >= freeze_at) { frozen = true; freeze_at = 0; }
        drive2031_set_host(&simulated_1541, adapter_ieee_lines(), adapter_ieee_data());
        if (frozen || dead) simulated_1541.cpu.cycles = now_us;
        else drive1541_run_until(&simulated_1541, now_us);
    } else if (drive_kind == DRIVE_1581) {
        if (freeze_at && now_us >= freeze_at) { frozen = true; freeze_at = 0; resets_when_frozen = simulated_1581.resets; }
        drive1581_set_host_wires(&simulated_1581, adapter_iec_wires());
        if (frozen && simulated_1581.resets != resets_when_frozen) frozen = false;
        if (frozen || dead) simulated_1581.time = 2 * now_us;
        else drive1581_run_until(&simulated_1581, now_us);
    } else if (drive_kind == DRIVE_IEEE) {
        if (freeze_at && now_us >= freeze_at) { ieee_drive.frozen = true; freeze_at = 0; }
        if (dead) { ieee_drive.frozen = true; ieee_drive.lines = IEEE_LINE_NDAC | IEEE_LINE_NRFD; }
        else drive_ieee_run(&ieee_drive, now_us, adapter_ieee_lines(), adapter_ieee_data());
    }
}

/* ---- the USB cable, computer side ---- */
static void endpoint_empty(endpoint *e) { e->waiting = 0; e->position = 0; }

static void finish(host_transfer *t, int result) { t->active = false; t->result = result; }

static void run_usb(void)
{
    endpoint *out = &endpoints[EP_OUT], *in = &endpoints[EP_IN];
    if (transfer_out.active && clock_ticks >= transfer_out.next_packet) {
        if (out->stalled) finish(&transfer_out, ZB_STALLED);
        else if (out->waiting < 2) {
            int size = transfer_out.length - transfer_out.done;
            if (size > PACKET_SIZE) size = PACKET_SIZE;
            memcpy(out->packet[out->waiting], transfer_out.data + transfer_out.done, (size_t)size);
            out->length[out->waiting++] = size;
            transfer_out.done += size;
            transfer_out.next_packet = clock_ticks + 45 * TICKS_PER_US;
            if (transfer_out.done == transfer_out.length) finish(&transfer_out, transfer_out.done);
        }
    }
    if (transfer_in.active && clock_ticks >= transfer_in.next_packet) {
        if (in->stalled) finish(&transfer_in, ZB_STALLED);
        else if (in->waiting) {
            int size = in->length[0], space = transfer_in.length - transfer_in.done;
            if (size > space) { finish(&transfer_in, ZB_USB_ERROR); return; }   /* babble */
            memcpy(transfer_in.data + transfer_in.done, in->packet[0], (size_t)size);
            memcpy(in->packet[0], in->packet[1], PACKET_SIZE);
            in->length[0] = in->length[1]; in->waiting--;
            transfer_in.done += size;
            transfer_in.next_packet = clock_ticks + 45 * TICKS_PER_US;
            if (size < PACKET_SIZE || transfer_in.done == transfer_in.length) finish(&transfer_in, transfer_in.done);
        }
    }
}

static bool host_has_news(void)
{
    return control_done || (transfer_in.length && !transfer_in.active) || (transfer_out.length && !transfer_out.active);
}

/* ---- time ---- */
static void to_host(void) { running_firmware = false; swapcontext(&firmware_context, &host_context); running_firmware = true; }

static void deliver_control_request(void)
{
    uint8_t previous = selected_endpoint;
    control_pending = false; in_interrupt = true; control_accepted = false; control_reply_length = 0;
    selected_endpoint = EP_CONTROL;
    EVENT_USB_Device_UnhandledControlRequest();
    selected_endpoint = previous;
    in_interrupt = false; control_done = true;
}

static void advance(uint64_t ticks)
{
    uint64_t end = clock_ticks + ticks;
    do {
        uint64_t step = end - clock_ticks;
        if (step > 8 * TICKS_PER_US) step = 8 * TICKS_PER_US;
        clock_ticks += step;
        run_drive();
        run_usb();
        if (unplug_at && clock_ticks >= unplug_at * TICKS_PER_US) adapter_gone = true;
        if (clock_ticks - last_watchdog > 1000000ull * TICKS_PER_US && !adapter_gone) {
            if (getenv("ZB_SIM_STATS")) fprintf(stderr, "simulator: the adapter's watchdog restarted it\n");
            adapter_gone = true;
        }
        if (adapter_gone || host_has_news() || clock_ticks >= return_to_host_at) to_host();
        if (control_pending && interrupts_on && !in_interrupt) deliver_control_request();
    } while (clock_ticks < end);
}

/* ---- what the firmware sees ---- */
/* A pointer handed out here is written just after this returns, so the change
 * reaches the wires at the next access, a fraction of a microsecond later. */
uint8_t *sim_port(int port) { advance(ACCESS_TICKS); return &port_value[port]; }
uint8_t *sim_direction(int port) { advance(ACCESS_TICKS); return &port_direction[port]; }

uint8_t sim_pins(int port)
{
    uint8_t pins = 0;
    advance(ACCESS_TICKS);
    if (is_ieee()) {
        uint8_t low = adapter_ieee_lines() | drive_ieee_lines();
        if (port == SIM_PORT_B) return (uint8_t)~(adapter_ieee_data() | drive_ieee_data());
        if (port == SIM_PORT_C) {
            if (!(low & IEEE_LINE_DAV)) pins |= 0x10;
            if (!(low & IEEE_LINE_EOI)) pins |= 0x20;
            if (!(low & IEEE_LINE_ATN)) pins |= 0x40;
            return pins;
        }
        pins = port_value[SIM_PORT_D] & port_direction[SIM_PORT_D];
        if (!(low & IEEE_LINE_NRFD)) pins |= 0x02;
        if (!(low & IEEE_LINE_NDAC)) pins |= 0x04;
        if (!(low & IEEE_LINE_IFC)) pins |= 0x80;
        return pins | 0x20;
    } else {
        uint8_t low = adapter_iec_wires() | (drive_kind == DRIVE_1541 ? drive1541_wires(&simulated_1541) | (has_another ? drive1541_wires(&another_1541) : 0) : drive_kind == DRIVE_1581 ? drive1581_wires(&simulated_1581) : 0);
        if (port == SIM_PORT_B) return port_value[SIM_PORT_B];
        if (port == SIM_PORT_C) {                 /* nothing on the IEEE-488 connector: only the pull-ups */
            pins = port_value[SIM_PORT_C] & 0x80;
            if (!(port_direction[SIM_PORT_C] & 0x10) && (port_value[SIM_PORT_C] & 0x10)) pins |= 0x10;
            if (!(port_direction[SIM_PORT_C] & 0x20) && (port_value[SIM_PORT_C] & 0x20)) pins |= 0x20;
            return (uint8_t)(pins | (low & WIRE_ATN ? 0 : 0x40));
        }
        pins = (uint8_t)(port_value[SIM_PORT_D] & 0x59);
        if (!(low & WIRE_CLOCK)) pins |= 0x02;
        if (!(low & WIRE_DATA)) pins |= 0x04;
        if (!(low & WIRE_RESET)) pins |= 0x80;
        return pins | 0x20;
    }
}

void sim_delay_us(double us) { if (us > 0) advance((uint64_t)(us * TICKS_PER_US + 0.5)); }
void sim_watchdog_reset(void) { advance(1); last_watchdog = clock_ticks; }
void sim_interrupts(bool enabled) { interrupts_on = enabled; advance(1); }

void USB_Init(void) { USB_DeviceState = DEVICE_STATE_Configured; EVENT_USB_Device_Connect(); EVENT_USB_Device_ConfigurationChanged(); }
void USB_ShutDown(void) { adapter_gone = true; }
bool Endpoint_ConfigureEndpoint(uint8_t n, uint8_t type, uint8_t direction, uint16_t size, uint8_t banks)
{ (void)type; (void)direction; (void)size; (void)banks; endpoint_empty(&endpoints[n]); endpoints[n].stalled = false; return true; }
void Endpoint_SelectEndpoint(uint8_t n) { selected_endpoint = n; }
uint8_t Endpoint_GetCurrentEndpoint(void) { return selected_endpoint; }

static endpoint *here(void) { return &endpoints[selected_endpoint]; }

bool Endpoint_IsINReady(void) { advance(ACCESS_TICKS); return selected_endpoint == EP_CONTROL || here()->waiting < 2; }

bool Endpoint_IsReadWriteAllowed(void)
{
    endpoint *e = here();
    advance(ACCESS_TICKS);
    if (selected_endpoint == EP_IN) return e->waiting < 2 && e->position < PACKET_SIZE;
    return e->waiting && e->position < e->length[0];
}

bool Endpoint_IsStalled(void) { return here()->stalled; }
void Endpoint_ClearStall(void) { here()->stalled = false; }
void Endpoint_StallTransaction(void) { here()->stalled = true; }
void Endpoint_ResetFIFO(uint8_t n) { endpoint_empty(&endpoints[n]); }
void Endpoint_ResetDataToggle(void) { }
uint16_t Endpoint_BytesInEndpoint(void)
{ endpoint *e = here(); return (uint16_t)(selected_endpoint == EP_IN ? e->position : e->waiting ? e->length[0] - e->position : 0); }

void Endpoint_ClearIN(void)
{
    endpoint *e = here();
    if (selected_endpoint == EP_CONTROL) { control_accepted = true; return; }
    if (e->waiting < 2) { memcpy(e->packet[e->waiting], e->filling, PACKET_SIZE); e->length[e->waiting++] = e->position; }
    e->position = 0;
    advance(ACCESS_TICKS);
}

void Endpoint_ClearOUT(void)
{
    endpoint *e = here();
    if (selected_endpoint == EP_CONTROL) return;
    if (e->waiting) { memcpy(e->packet[0], e->packet[1], PACKET_SIZE); e->length[0] = e->length[1]; e->waiting--; }
    e->position = 0;
    advance(ACCESS_TICKS);
}

void Endpoint_ClearSETUP(void) { control_accepted = true; }
uint8_t Endpoint_Read_Byte(void) { endpoint *e = here(); return e->packet[0][e->position++ % PACKET_SIZE]; }
void Endpoint_Write_Byte(uint8_t value) { endpoint *e = here(); if (e->position < PACKET_SIZE) e->filling[e->position++] = value; }

uint8_t Endpoint_Write_Control_Stream_LE(const void *buffer, uint16_t length)
{ memcpy(control_reply, buffer, length); control_reply_length = length; return 0; }

static uint8_t wait_until_ready(void)
{
    uint64_t give_up = clock_ticks + 100000ull * TICKS_PER_US;
    for (;;) {
        if (selected_endpoint == EP_IN ? Endpoint_IsINReady() : (advance(ACCESS_TICKS), here()->waiting > 0)) return 0;
        if (here()->stalled) return 1;
        if (clock_ticks >= give_up) return 3;
    }
}

static uint8_t stream(uint8_t *buffer, uint16_t length, StreamCallbackPtr_t callback, int kind)
{
    if (wait_until_ready()) return 1;
    while (length) {
        if (!Endpoint_IsReadWriteAllowed()) {
            if (kind == 'w') Endpoint_ClearIN(); else Endpoint_ClearOUT();
            if (callback && callback() == STREAMCALLBACK_Abort) return 2;
            if (wait_until_ready()) return 1;
        } else {
            if (kind == 'w') Endpoint_Write_Byte(*buffer++);
            else { uint8_t value = Endpoint_Read_Byte(); if (kind == 'r') *buffer++ = value; }
            length--;
        }
    }
    return 0;
}
uint8_t Endpoint_Discard_Stream(uint16_t n, StreamCallbackPtr_t c) { return stream(NULL, n, c, 'd'); }
uint8_t Endpoint_Read_Stream_LE(void *b, uint16_t n, StreamCallbackPtr_t c) { return stream(b, n, c, 'r'); }
uint8_t Endpoint_Write_Stream_LE(const void *b, uint16_t n, StreamCallbackPtr_t c) { return stream((uint8_t *)(uintptr_t)b, n, c, 'w'); }

/* ---- what ZoomBlaster sees ---- */
static bool run_until_news(uint64_t deadline)
{
    while (!host_has_news() && !adapter_gone && clock_ticks < deadline) {
        uint64_t slice = clock_ticks + 1000 * TICKS_PER_US;
        return_to_host_at = slice < deadline ? slice : deadline;
        running_firmware = true;
        swapcontext(&host_context, &firmware_context);
        running_firmware = false;
        if (cancel_at && clock_ticks >= cancel_at * TICKS_PER_US) { zb_cancel_requested = 1; cancel_at = 0; }
        if (zb_on_wait) zb_on_wait();
        if (zb_cancel_now && !control_pending && !control_done) return false;
    }
    return host_has_news();
}

static uint64_t deadline_in(int milliseconds) { return clock_ticks + (uint64_t)milliseconds * 1000 * TICKS_PER_US; }

static int bulk(host_transfer *t, uint8_t *data, int length, int timeout_ms)
{
    int result;
    if (adapter_gone) return ZB_GONE;
    if (zb_cancel_now) return ZB_CANCELLED;
    *t = (host_transfer){ true, data, length, 0, 0, clock_ticks + 120 * TICKS_PER_US };
    if (run_until_news(deadline_in(timeout_ms))) result = t->result;
    else result = adapter_gone ? ZB_GONE : zb_cancel_now ? ZB_CANCELLED : ZB_TIMEOUT;
    memset(t, 0, sizeof *t);
    return result;
}
static int sim_bulk_out(zb_transport *t, const uint8_t *d, int n, int ms) { (void)t; return bulk(&transfer_out, (uint8_t *)(uintptr_t)d, n, ms); }
static int sim_bulk_in(zb_transport *t, uint8_t *d, int n, int ms) { (void)t; return bulk(&transfer_in, d, n, ms); }

static int control(uint8_t type, uint8_t request, uint8_t *data, int length, int timeout_ms)
{
    if (adapter_gone) return ZB_GONE;
    USB_ControlRequest.bmRequestType = type; USB_ControlRequest.bRequest = request;
    control_pending = true; control_done = false;
    run_until_news(deadline_in(timeout_ms));
    if (adapter_gone) return ZB_GONE;
    if (!control_done) { control_pending = false; return ZB_TIMEOUT; }
    control_done = false;
    if (!control_accepted) return ZB_STALLED;
    if (length > control_reply_length) length = control_reply_length;
    if (data) memcpy(data, control_reply, (size_t)length);
    return length;
}
static int sim_control_in(zb_transport *t, uint8_t r, uint8_t *d, int n, int ms) { (void)t; return control(0xa0, r, d, n, ms); }
static int sim_control_out(zb_transport *t, uint8_t r, int ms) { (void)t; return control(0x20, r, NULL, 0, ms); }

static void sim_sleep_ms(zb_transport *t, int ms)
{
    uint64_t end = deadline_in(ms);
    (void)t;
    while (clock_ticks < end && !adapter_gone) {
        return_to_host_at = end;
        swapcontext(&host_context, &firmware_context);
    }
    if (adapter_gone) clock_ticks = end > clock_ticks ? end : clock_ticks;
}

/* The adapter's own light. It does not blink here, but it is on when it would. */
bool simulator_light(void) { return port_value[SIM_PORT_C] & 4; }

static int sim_clear_stalls(zb_transport *t)
{
    if (adapter_gone) return ZB_GONE;
    sim_sleep_ms(t, 1);
    endpoint_empty(&endpoints[EP_IN]); endpoint_empty(&endpoints[EP_OUT]);
    endpoints[EP_IN].stalled = endpoints[EP_OUT].stalled = false;
    return ZB_OK;
}
static uint64_t sim_now_ms(zb_transport *t) { (void)t; return clock_ticks / TICKS_PER_US / 1000; }

static void sim_close(zb_transport *t)
{
    const char *save = getenv("ZB_SIM_SAVE");
    /* A 1581 keeps the last track in its memory and writes it a moment later. */
    if (save && drive_kind == DRIVE_1581 && !adapter_gone) sim_sleep_ms(t, 3000);
    if (save && (drive_kind == DRIVE_1541 || drive_kind == DRIVE_2031) && !drive1541_save_raw(&simulated_1541, save)) fail("cannot save the disk");
    if (save && drive_kind == DRIVE_1581 && !drive1581_save(&simulated_1581, save)) fail("cannot save the disk");
    if (save && drive_kind == DRIVE_IEEE) {
        FILE *file = fopen(save, "wb");
        size_t size = ieee_drive.msd ? 174848 : ieee_drive.sides == 2 ? 1066496 : 533248;
        if (!file || fwrite(ieee_drive.image[0], 1, size, file) != size || fclose(file)) fail("cannot save the disk");
    }
    if (getenv("ZB_SIM_STATS"))
        fprintf(stderr, "simulator: %.1f s of simulated time, %u drive resets\n", (double)clock_ticks / TICKS_PER_US / 1e6, (unsigned)(simulated_1541.resets + simulated_1581.resets));
    if (getenv("ZB_SIM_STATS") && drive_kind == DRIVE_1581) fprintf(stderr, "simulator: the drive's light was on for %.1f s, and is %s\n", (double)simulated_1581.light_time / 2e6, simulated_1581.port_a & 0x40 ? "on" : "off");
    free(t);
}

/* ---- setting the scene ---- */
static const char *setting(const char *name, const char *otherwise) { const char *v = getenv(name); return v && *v ? v : otherwise; }
static uint64_t setting_ms(const char *name) { return strtoull(setting(name, "0"), NULL, 10) * 1000; }

static uint8_t *load(const char *name, size_t size)
{
    uint8_t *data = calloc(1, size);
    FILE *file = fopen(name, "rb");
    if (!file || fread(data, 1, size, file) != size) fail("cannot read the disk image");
    fclose(file);
    return data;
}

static void firmware_entry(void) { firmware_main(); fail("the firmware ended"); }

static void scene(void)
{
    const char *kind = setting("ZB_SIM_DRIVE", "1541"), *disk = setting("ZB_SIM_DISK", NULL), *second = setting("ZB_SIM_DISK1", NULL);
    static uint8_t errors[8192];
    int device = atoi(setting("ZB_SIM_DEVICE", "8")), track, sector, code, used;
    size_t size = 174848;
    int sides = 1;
    memset(errors, 1, sizeof errors);
    freeze_at = setting_ms("ZB_SIM_FREEZE_MS"); dead_at = setting_ms("ZB_SIM_DEAD_MS");
    cancel_at = setting_ms("ZB_SIM_CANCEL_MS"); unplug_at = setting_ms("ZB_SIM_UNPLUG_MS");
    if (!strcmp(kind, "1541")) drive_kind = DRIVE_1541;
    else if (!strcmp(kind, "1571")) { drive_kind = DRIVE_1541; sides = 2; size *= 2; }
    else if (!strcmp(kind, "1581")) { drive_kind = DRIVE_1581; size = D81_SIZE; }
    else if (!strcmp(kind, "none")) drive_kind = DRIVE_NONE;
    else if (!strcmp(kind, "2031")) drive_kind = DRIVE_2031;
    else {
        drive_kind = DRIVE_IEEE;
        ieee_drive.device_number = device;
        ieee_drive.job_delay_us = setting_ms("ZB_SIM_JOB_MS") ? setting_ms("ZB_SIM_JOB_MS") : 20000;
        ieee_drive.shaky_percent = (unsigned)atoi(setting("ZB_SIM_SHAKY", "70"));
        /* sfd1001, 8250, 8050 (with DOS 2.5) or 8050-27 (with DOS 2.7);
         * or msd (an SD-2) and msd1 (an SD-1) on IEEE-488 */
        ieee_drive.msd = !strncmp(kind, "msd", 3);
        ieee_drive.msd_race_percent = (unsigned)atoi(setting("ZB_SIM_MSD_RACE", "0"));
        ieee_drive.msd_decode_us = setting_ms("ZB_SIM_MSD_DECODE_US") ? setting_ms("ZB_SIM_MSD_DECODE_US") / 1000 : 4000;
        ieee_drive.sides = strncmp(kind, "8050", 4) && !ieee_drive.msd ? 2 : 1;
        ieee_drive.drives = strcmp(kind, "sfd1001") && strcmp(kind, "msd1") ? 2 : 1;
        ieee_drive.rom_magic = strcmp(kind, "8050") ? 0xc611 : 0xf2e9;
        ieee_drive.dos_checksums[0] = strcmp(kind, "8050") ? 0x0073b8b2 : 0x3cbd2756;
        ieee_drive.dos_checksums[1] = strcmp(kind, "8050") ? 0xde9b6132 : 0xc7532d90;
        ieee_drive.controller_rom_size = getenv("ZB_SIM_ODD_ROM") ? 0 : 1024;
        ieee_drive.controller_checksum = ieee_drive.drives == 1 ? 0xf0aa31bd : 0xbab998c9;
        ieee_drive.controller_crashes = getenv("ZB_SIM_CONTROLLER_CRASH") != NULL;
        ieee_drive.odd_dos = getenv("ZB_SIM_ODD_DOS") != NULL;
        drive_ieee_make_roms(&ieee_drive);
        ieee_drive.freeze_at_block = strtoull(setting("ZB_SIM_FREEZE_BLOCK", "0"), NULL, 10);
        size = ieee_drive.msd ? 174848 : ieee_drive.sides == 2 ? 1066496 : 533248;
    }
    for (const char *p = setting("ZB_SIM_ERRORS", ""); sscanf(p, "%d:%d:%d%n", &track, &sector, &code, &used) == 3; ) {
        int block = sector;
        for (int t = 1; t < track; t++)
            block += drive_kind == DRIVE_1541 || drive_kind == DRIVE_2031 || ieee_drive.msd ? ((t - 1) % 35 < 17 ? 21 : (t - 1) % 35 < 24 ? 19 : (t - 1) % 35 < 30 ? 18 : 17)
                   : drive_kind == DRIVE_1581 ? 40 : ((t - 1) % 77 < 39 ? 29 : (t - 1) % 77 < 53 ? 27 : (t - 1) % 77 < 64 ? 25 : 23);
        errors[block] = (uint8_t)code;
        p += used; if (*p == ',') p++;
    }
    if (drive_kind == DRIVE_1541) {
        if (!drive1541_load_rom(&simulated_1541, setting("ZB_SIM_ROM", ""))) fail("set ZB_SIM_ROM to a 1541 (16 KB) or 1571 (32 KB) DOS ROM file");
        drive1541_power_on(&simulated_1541, device);
        if (disk && strstr(disk, ".raw")) { if (!drive1541_load_raw(&simulated_1541, disk)) fail("cannot read the raw disk"); }
        else if (disk) drive1541_insert_disk(&simulated_1541, load(disk, size), errors, sides);
        else if (getenv("ZB_SIM_BLANK")) drive1541_insert_blank(&simulated_1541);
        if (getenv("ZB_SIM_ANOTHER")) {
            has_another = true;
            if (!drive1541_load_rom(&another_1541, setting("ZB_SIM_ROM", ""))) fail("cannot read the ROM");
            drive1541_power_on(&another_1541, atoi(getenv("ZB_SIM_ANOTHER")));
        }
        simulated_1541.write_protected = getenv("ZB_SIM_PROTECTED") != NULL;
    } else if (drive_kind == DRIVE_2031) {
        if (!drive1541_load_rom(&simulated_1541, setting("ZB_SIM_ROM", ""))) fail("set ZB_SIM_ROM to a 2031 (16 KB) DOS ROM file");
        simulated_1541.is_2031 = true;
        drive1541_power_on(&simulated_1541, device);
        if (disk && strstr(disk, ".raw")) { if (!drive1541_load_raw(&simulated_1541, disk)) fail("cannot read the raw disk"); }
        else if (disk) drive1541_insert_disk(&simulated_1541, load(disk, size), errors, 1);
        else if (getenv("ZB_SIM_BLANK")) drive1541_insert_blank(&simulated_1541);
        simulated_1541.write_protected = getenv("ZB_SIM_PROTECTED") != NULL;
    } else if (drive_kind == DRIVE_1581) {
        if (!drive1581_load_rom(&simulated_1581, setting("ZB_SIM_ROM", ""))) fail("set ZB_SIM_ROM to a 32 KB 1581 DOS ROM file");
        if (disk) drive1581_insert_disk(&simulated_1581, load(disk, size), errors);
        simulated_1581.disk_inside = disk || getenv("ZB_SIM_BLANK");
        simulated_1581.write_protected = getenv("ZB_SIM_PROTECTED") != NULL;
        drive1581_power_on(&simulated_1581, device);
    } else if (drive_kind == DRIVE_IEEE) {
        if (disk) ieee_drive.image[0] = load(disk, size);
        if (second) ieee_drive.image[1] = load(second, size);
        if (getenv("ZB_SIM_BLANK")) { ieee_drive.blank = true; ieee_drive.image[0] = calloc(1, size); }
        ieee_drive.one_byte_only = getenv("ZB_SIM_ONE_BYTE") != NULL;
        ieee_drive.write_protected = getenv("ZB_SIM_PROTECTED") != NULL;
        ieee_drive.errors[0] = errors;
        drive_ieee_power_on(&ieee_drive);
    }
}

zb_transport *zb_transport_open(int adapter_number, zb_result *result)
{
    static uint8_t firmware_stack[256 * 1024];
    zb_transport *t = calloc(1, sizeof *t);
    (void)adapter_number;
    *t = (zb_transport){ sim_bulk_out, sim_bulk_in, sim_control_in, sim_control_out, sim_clear_stalls, sim_sleep_ms, sim_now_ms, sim_close };
    scene();
    getcontext(&firmware_context);
    firmware_context.uc_stack.ss_sp = firmware_stack;
    firmware_context.uc_stack.ss_size = sizeof firmware_stack;
    makecontext(&firmware_context, firmware_entry, 0);
    /* The drive was switched on two seconds ago. */
    sim_sleep_ms(t, atoi(setting("ZB_SIM_ON_MS", "2000")));
    if (atoi(setting("ZB_SIM_START_JAMMED", "0"))) {
        /* As if a program had been killed while reading: the adapter is still
         * waiting for a sector that nobody will ever collect. */
        uint8_t info[8], listen[] = { 9, 0x12, 2, 0, 0x28, 0x6f }, wait[] = { 28, 1, 1, 0 };
        if (is_ieee()) wait[0] = 9, wait[1] = 0x10, wait[2] = 200;
        sim_control_in(t, 1, info, 8, 1000);
        sim_bulk_out(t, listen, 4, 1000); sim_bulk_out(t, listen + 4, 2, 1000);
        sim_sleep_ms(t, 50);
        sim_bulk_out(t, wait, 4, 1000);
        sim_sleep_ms(t, 400);
    }
    *result = adapter_gone ? ZB_GONE : ZB_OK;
    return t;
}
