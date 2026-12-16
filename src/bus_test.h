/* ZoomBlaster: does everything sent to a drive arrive as it was sent?
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ZB_BUS_TEST_H
#define ZB_BUS_TEST_H
#include "drive.h"

/* Sends test data to a buffer in the drive's memory and reads it back. The disk
 * is not touched; none needs to be in the drive. Prints what it finds.
 * *all_good: everything arrived, if needed after another try. */
zb_result zb_bus_test(zb_drive *drive, bool *all_good);
#endif
