/* ZoomBlaster: REL files, which consist of records of equal size and have an
 * index, the "side sectors", so that programs can jump to any record.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ZB_RELATIVE_H
#define ZB_RELATIVE_H
#include "directory.h"
#include "file_writer.h"

/* 8250, SFD-1001 and 1581 have one more index level, the "super side sector".
 * Returns 1 or 0, or a negative zb_result. */
int zb_has_super_index(zb_drive *drive);
int zb_index_blocks(size_t size, bool super_index);
/* A REL file always ends with as many empty records as fit into its last block. */
size_t zb_relative_size(size_t size, int record_length);
void zb_add_empty_records(uint8_t *data, size_t from, size_t to, int record_length);

/* Makes one REL file out of two ordinary ones: the records, which are compared
 * with `file` first (without the last byte, if that ends a block), and one whose blocks are used for the index. *differs: what
 * is on the disk is not right, so nothing was joined. */
zb_result zb_join_relative(zb_disk_transfer *transfer, const zb_new_file *file, const char *index_name, bool super_index, bool *differs);

/* Between zb_start_sectors and zb_end_sectors: makes sure that the index leads
 * to the file's sectors. `whole`: to each of them, in the right order, for which
 * the file has to be read. If not, `problem` tells what is wrong. */
zb_result zb_check_index(zb_disk_transfer *transfer, const zb_directory_entry *entry, bool whole, char *problem, size_t problem_size);
#endif
