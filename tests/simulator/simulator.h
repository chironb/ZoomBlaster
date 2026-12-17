/* ZoomBlaster test simulator: a ZoomFloppy running its real firmware, wired to
 * a simulated drive.
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Settings come from the environment so the finished programs can be tested
 * as they are:
 *   ZB_SIM_DRIVE          1541 (default), 1571, 1581, sfd1001, 8050, 8250 or none
 *   ZB_SIM_ROM            file with the DOS ROM of a 1541 (16 KB), 1571 or 1581
 *   ZB_SIM_DISK           disk image in the drive (ZB_SIM_DISK1: second drive)
 *   ZB_SIM_BLANK          a disk that was never formatted, instead of an image
 *   ZB_SIM_PROTECTED      the disk is write protected
 *   ZB_SIM_SAVE           save the disk here at the end (1541: raw; use a name
 *                         ending in .raw, which ZB_SIM_DISK can load again)
 *   ZB_SIM_SHAKY          percent of the bytes 3F 7F BF FF that an IEEE-488 drive
 *                         gets wrong just after it was addressed (default 70)
 *   ZB_SIM_ERRORS         list of track:sector:code, e.g. "17:3:5,20:1:4"
 *   ZB_SIM_DEVICE         device number, default 8
 *   ZB_SIM_ON_MS          how long ago the drive was switched on, default 2000
 *   ZB_SIM_FREEZE_MS      the drive locks up at this time, until it is reset
 *   ZB_SIM_FREEZE_BLOCK   IEEE-488 drives: lock up at the Nth block read
 *   ZB_SIM_JOB_MS         IEEE-488 drives: delay before each read, default 20
 *   ZB_SIM_DEAD_MS        the drive dies for good at this time
 *   ZB_SIM_START_JAMMED   1: an earlier program was killed in mid-command
 *   ZB_SIM_CANCEL_MS      press Ctrl+C at this time
 *   ZB_SIM_UNPLUG_MS      pull the USB cable at this time
 *   ZB_SIM_STATS          1: report simulated time and drive resets at the end
 */
#ifndef ZB_SIMULATOR_H
#define ZB_SIMULATOR_H
#endif
