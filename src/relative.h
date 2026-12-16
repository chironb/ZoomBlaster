/* ZoomBlaster: REL files, which consist of records of equal size and have an
 * index, the "side sectors", so that programs can jump to any record.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ZB_RELATIVE_H
#define ZB_RELATIVE_H
#include "directory.h"
#include "file_writer.h"

/* Blocks for the records and for the index. */
int zb_relative_blocks(size_t size, bool super_index);
/* 8250, SFD-1001 and 1581 have one more index level. */
bool zb_has_super_index(const zb_drive *drive);

/* Lets the drive make a REL file of the right size, full of empty records.
 * *made: something may be on the disk now. */
zb_result zb_make_relative(zb_disk_transfer *transfer, const zb_new_file *file, bool *made, zb_block_counter on_block, void *context);
/* Puts the contents into it. */
zb_result zb_fill_relative(zb_disk_transfer *transfer, const zb_new_file *file, zb_block_counter on_block, void *context);

/* Between zb_start_sectors and zb_end_sectors: makes sure that the index leads
 * to the same sectors, in the same order, as the file itself. If not, `problem`
 * tells what is wrong; otherwise it is empty. */
zb_result zb_check_index(zb_disk_transfer *transfer, const zb_directory_entry *entry, char *problem, size_t problem_size);
/* The drive fills the last sector with empty records: a 255 and then zeros. */
bool zb_only_empty_records(const uint8_t *data, size_t size, int record_length);
#endif
