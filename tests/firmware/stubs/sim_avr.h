/* ZoomBlaster test simulator: pretends to be the ZoomFloppy's ATmega32U2 and
 * the parts of the LUFA USB library that its firmware uses, so the original
 * firmware source compiles and runs on a PC. Every chip access goes through
 * simulator.c, which keeps time.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ZB_SIM_AVR_H
#define ZB_SIM_AVR_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

enum { SIM_PORT_B, SIM_PORT_C, SIM_PORT_D };
uint8_t *sim_port(int port);
uint8_t *sim_direction(int port);
uint8_t sim_pins(int port);
void sim_delay_us(double microseconds);
void sim_watchdog_reset(void);
void sim_interrupts(bool enabled);

#define PORTB (*sim_port(SIM_PORT_B))
#define PORTC (*sim_port(SIM_PORT_C))
#define PORTD (*sim_port(SIM_PORT_D))
#define DDRB (*sim_direction(SIM_PORT_B))
#define DDRC (*sim_direction(SIM_PORT_C))
#define DDRD (*sim_direction(SIM_PORT_D))
#define PINB sim_pins(SIM_PORT_B)
#define PINC sim_pins(SIM_PORT_C)
#define PIND sim_pins(SIM_PORT_D)
#define _BV(bit) (1 << (bit))

extern volatile uint16_t OCR1A;
extern volatile uint8_t TCCR1B, TIFR1;
#define OCF1A 1
#define WGM12 3
#define CS02 2
#define CS00 0
#define INTF0 0
#define INT0 0
#define ISC00 0
#define ISC01 1

#define PROGMEM
#define PSTR(text) (text)
#define pgm_read_byte(address) (*(const uint8_t *)(address))
#define strncpy_P(to, from, size) strncpy((to), (from), (size))
#define __AVR_LIBC_VERSION_STRING__ "simulated"

#define cli() sim_interrupts(false)
#define sei() sim_interrupts(true)
#define wdt_reset() sim_watchdog_reset()
#define wdt_disable() ((void)0)
#define wdt_enable(period) ((void)0)
#define WDTO_1S 6
#define clock_prescale_set(value) ((void)0)
#define clock_div_1 0
#define _delay_us(x) sim_delay_us(x)
#define _delay_ms(x) sim_delay_us((x) * 1000.0)

/* ---- LUFA ---- */
#define ENDPOINT_DIR_OUT 0x00
#define ENDPOINT_DIR_IN 0x80
#define ENDPOINT_BANK_DOUBLE 4
#define EP_TYPE_BULK 2
#define CONTROL_REQTYPE_TYPE 0x60
#define CONTROL_REQTYPE_DIRECTION 0x80
#define REQTYPE_CLASS 0x20
#define REQDIR_DEVICETOHOST 0x80
#define STREAMCALLBACK_Continue 0
#define STREAMCALLBACK_Abort 1
#define DEVICE_STATE_Configured 4
typedef uint8_t (*StreamCallbackPtr_t)(void);
typedef struct { uint8_t bmRequestType, bRequest; } USB_Request_Header_t;
extern USB_Request_Header_t USB_ControlRequest;
extern volatile uint8_t USB_DeviceState;

void USB_Init(void);
void USB_ShutDown(void);
bool Endpoint_ConfigureEndpoint(uint8_t number, uint8_t type, uint8_t direction, uint16_t size, uint8_t banks);
void Endpoint_SelectEndpoint(uint8_t number);
uint8_t Endpoint_GetCurrentEndpoint(void);
bool Endpoint_IsReadWriteAllowed(void);
bool Endpoint_IsINReady(void);
bool Endpoint_IsStalled(void);
void Endpoint_ClearStall(void);
void Endpoint_StallTransaction(void);
void Endpoint_ResetFIFO(uint8_t number);
void Endpoint_ResetDataToggle(void);
uint16_t Endpoint_BytesInEndpoint(void);
void Endpoint_ClearIN(void);
void Endpoint_ClearOUT(void);
void Endpoint_ClearSETUP(void);
uint8_t Endpoint_Read_Byte(void);
void Endpoint_Write_Byte(uint8_t value);
uint8_t Endpoint_Discard_Stream(uint16_t length, StreamCallbackPtr_t callback);
uint8_t Endpoint_Read_Stream_LE(void *buffer, uint16_t length, StreamCallbackPtr_t callback);
uint8_t Endpoint_Write_Stream_LE(const void *buffer, uint16_t length, StreamCallbackPtr_t callback);
uint8_t Endpoint_Write_Control_Stream_LE(const void *buffer, uint16_t length);
void EVENT_USB_Device_Connect(void);
void EVENT_USB_Device_Disconnect(void);
void EVENT_USB_Device_ConfigurationChanged(void);
void EVENT_USB_Device_UnhandledControlRequest(void);
#endif
