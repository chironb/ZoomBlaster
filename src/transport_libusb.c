/* ZoomBlaster: the real USB cable, through libusb 1.0.
 *
 * On Windows this works with the driver that OpenCBM's ZoomFloppy package
 * installs (WinUSB). Every wait has a time limit and notices Ctrl+C.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "transport.h"
#include "log.h"
#include <libusb.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

enum { ZOOMFLOPPY_VENDOR = 0x16d0, ZOOMFLOPPY_PRODUCT = 0x0504, ENDPOINT_IN = 0x83, ENDPOINT_OUT = 0x04 };

typedef struct usb_transport { zb_transport functions; libusb_context *context; libusb_device_handle *device; } usb_transport;

static uint64_t now(void)
{
#ifdef _WIN32
    LARGE_INTEGER ticks, per_second;             /* GetTickCount only moves every 16 ms */
    QueryPerformanceFrequency(&per_second);
    QueryPerformanceCounter(&ticks);
    return (uint64_t)(ticks.QuadPart / per_second.QuadPart * 1000 + ticks.QuadPart % per_second.QuadPart * 1000 / per_second.QuadPart);
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
#endif
}

static uint64_t usb_now_ms(zb_transport *t) { (void)t; return now(); }

static void usb_sleep_ms(zb_transport *t, int ms)
{
    (void)t;
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec wait = { ms / 1000, (long)(ms % 1000) * 1000000 };
    nanosleep(&wait, NULL);
#endif
}

static int translate(int error, const char *what)
{
    if (error != LIBUSB_ERROR_TIMEOUT) zb_log("libusb, %s: %s", what, libusb_error_name(error));
    switch (error) {
    case LIBUSB_ERROR_TIMEOUT: return ZB_TIMEOUT;
    case LIBUSB_ERROR_PIPE: return ZB_STALLED;
    case LIBUSB_ERROR_NO_DEVICE: case LIBUSB_ERROR_NOT_FOUND: return ZB_GONE;
    case LIBUSB_ERROR_ACCESS: case LIBUSB_ERROR_BUSY: return ZB_BUSY;
    case LIBUSB_ERROR_NOT_SUPPORTED: return ZB_NO_DRIVER;
    case LIBUSB_ERROR_NO_MEM: return ZB_OUT_OF_MEMORY;
    default: return ZB_USB_ERROR;
    }
}

static void LIBUSB_CALL transfer_finished(struct libusb_transfer *transfer) { *(int *)transfer->user_data = 1; }

/* One transfer, started once and then watched, so that a time limit or Ctrl+C
 * can end it without losing track of it. */
static int bulk(zb_transport *t, uint8_t endpoint, uint8_t *data, int length, int timeout_ms)
{
    usb_transport *usb = (usb_transport *)t;
    struct libusb_transfer *transfer;
    uint64_t give_up = now() + (uint64_t)timeout_ms;
    int finished = 0, reason = 0, result;

    if (zb_cancel_requested) return ZB_CANCELLED;
    transfer = libusb_alloc_transfer(0);
    if (!transfer) return ZB_OUT_OF_MEMORY;
    libusb_fill_bulk_transfer(transfer, usb->device, endpoint, data, length, transfer_finished, &finished, 0);
    result = libusb_submit_transfer(transfer);
    if (result < 0) { libusb_free_transfer(transfer); return translate(result, "starting a transfer"); }
    while (!finished) {
        struct timeval slice = { 0, 20000 };
        result = libusb_handle_events_timeout_completed(usb->context, &slice, &finished);
        if (result < 0 && result != LIBUSB_ERROR_INTERRUPTED) { zb_log("libusb events: %s", libusb_error_name(result)); if (!reason) { reason = ZB_USB_ERROR; libusb_cancel_transfer(transfer); } }
        if (finished || reason) continue;
        if (zb_on_wait) zb_on_wait();
        if (zb_cancel_requested) reason = ZB_CANCELLED;
        else if (now() >= give_up) reason = ZB_TIMEOUT;
        if (reason) libusb_cancel_transfer(transfer);
    }
    switch (transfer->status) {
    case LIBUSB_TRANSFER_COMPLETED: result = transfer->actual_length; break;
    case LIBUSB_TRANSFER_CANCELLED: result = reason ? reason : ZB_USB_ERROR; break;
    case LIBUSB_TRANSFER_STALL: result = ZB_STALLED; break;
    case LIBUSB_TRANSFER_NO_DEVICE: result = ZB_GONE; break;
    default: zb_log("libusb transfer ended with status %d", (int)transfer->status); result = ZB_USB_ERROR; break;
    }
    libusb_free_transfer(transfer);
    return result;
}

static int usb_bulk_out(zb_transport *t, const uint8_t *data, int length, int timeout_ms)
{ return bulk(t, ENDPOINT_OUT, (uint8_t *)(uintptr_t)data, length, timeout_ms); }
static int usb_bulk_in(zb_transport *t, uint8_t *data, int length, int timeout_ms)
{ return bulk(t, ENDPOINT_IN, data, length, timeout_ms); }

static int usb_control_in(zb_transport *t, uint8_t request, uint8_t *data, int length, int timeout_ms)
{
    int result = libusb_control_transfer(((usb_transport *)t)->device, LIBUSB_REQUEST_TYPE_CLASS | LIBUSB_ENDPOINT_IN,
                                         request, 0, 0, data, (uint16_t)length, (unsigned)timeout_ms);
    return result < 0 ? translate(result, "control request") : result;
}

static int usb_control_out(zb_transport *t, uint8_t request, int timeout_ms)
{
    int result = libusb_control_transfer(((usb_transport *)t)->device, LIBUSB_REQUEST_TYPE_CLASS | LIBUSB_ENDPOINT_OUT,
                                         request, 0, 0, NULL, 0, (unsigned)timeout_ms);
    return result < 0 ? translate(result, "control request") : result;
}

static int usb_clear_stalls(zb_transport *t)
{
    libusb_device_handle *device = ((usb_transport *)t)->device;
    int in = libusb_clear_halt(device, ENDPOINT_IN), out = libusb_clear_halt(device, ENDPOINT_OUT);
    if (in < 0) return translate(in, "clearing the input stall");
    return out < 0 ? translate(out, "clearing the output stall") : 0;
}

static void usb_close(zb_transport *t)
{
    usb_transport *usb = (usb_transport *)t;
    if (usb->device) { libusb_release_interface(usb->device, 0); libusb_close(usb->device); }
    if (usb->context) libusb_exit(usb->context);
    free(usb);
}

zb_transport *zb_transport_open(int adapter_number, zb_result *result)
{
    usb_transport *usb = calloc(1, sizeof *usb);
    libusb_device **list = NULL;
    ssize_t count;
    int error, found = 0, configuration = 0;

    if (!usb) { *result = ZB_OUT_OF_MEMORY; return NULL; }
    usb->functions = (zb_transport){ usb_bulk_out, usb_bulk_in, usb_control_in, usb_control_out, usb_clear_stalls, usb_sleep_ms, usb_now_ms, usb_close };
    *result = ZB_NOT_FOUND;
    error = libusb_init(&usb->context);
    if (error < 0) { *result = (zb_result)translate(error, "starting"); usb->context = NULL; goto failed; }
    count = libusb_get_device_list(usb->context, &list);
    for (ssize_t i = 0; i < count; i++) {
        struct libusb_device_descriptor description;
        if (libusb_get_device_descriptor(list[i], &description) < 0) continue;
        if (description.idVendor != ZOOMFLOPPY_VENDOR || description.idProduct != ZOOMFLOPPY_PRODUCT) continue;
        if (found++ != adapter_number) continue;
        error = libusb_open(list[i], &usb->device);
        if (error < 0) {
            *result = (zb_result)translate(error, "opening the ZoomFloppy");
            if (error == LIBUSB_ERROR_NOT_FOUND) *result = ZB_NO_DRIVER;
            usb->device = NULL;
        } else *result = ZB_OK;
        break;
    }
    if (count >= 0) libusb_free_device_list(list, 1);
    zb_log("%d ZoomFloppy adapter(s) seen on USB", found);
    if (!usb->device) goto failed;

    if (libusb_get_configuration(usb->device, &configuration) < 0 || configuration != 1) libusb_set_configuration(usb->device, 1);
    error = libusb_claim_interface(usb->device, 0);
    if (error < 0) {
        *result = (zb_result)translate(error, "claiming the ZoomFloppy");
        if (error == LIBUSB_ERROR_NOT_FOUND) *result = ZB_NO_DRIVER;
        goto failed;
    }
    return &usb->functions;
failed:
    usb_close(&usb->functions);
    return NULL;
}
