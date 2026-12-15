/* ZoomBlaster test simulator: says "no tape drive here" to the original
 * ZoomFloppy firmware, which otherwise supports Commodore tape drives.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "xum1541.h"
volatile uint8_t TSR;
uint16_t Probe4TapeDevice(void) { return Tape_Status_OK_Tape_Device_Not_Present; }
void Enter_Tape_Mode(struct ProtocolFunctions **protocol) { (void)protocol; }
void Tape_Reset(bool whatever) { (void)whatever; }
#define NO_TAPE(name) uint16_t name(void) { return Tape_Status_ERROR; }
NO_TAPE(Tape_GetTapeFirmwareVersion) NO_TAPE(Tape_UploadConfig) NO_TAPE(Tape_DownloadConfig)
NO_TAPE(Tape_PrepareCapture) NO_TAPE(Tape_PrepareWrite) NO_TAPE(Tape_GetSense)
NO_TAPE(Tape_WaitForStopSense) NO_TAPE(Tape_WaitForPlaySense) NO_TAPE(Tape_MotorOn)
NO_TAPE(Tape_MotorOff) NO_TAPE(Tape_Capture) NO_TAPE(Tape_Write)
