#!/bin/sh
# Rebuilds src/drivecode_1541.h from the 6502 source in this folder.
# Only needed if you change the drive code. Needs ca65 and ld65 from cc65.
set -e
cd "$(dirname "$0")"
temporary=$(mktemp -d)
trap 'rm -rf "$temporary"' EXIT
output=../src/drivecode_1541.h
{
    echo "/* Made by drivecode/build.sh from the .a65 files there. Do not edit."
    echo " * See those files for their authors and license terms. */"
    echo "#include <stdint.h>"
} > "$temporary/out.h"
for name in turboread1541 turbowrite1541 turboread1571 turbowrite1571 s1 filewrite1541 filewrite1571 filewrite1581 s1w s1w-1581 fast1581 s1-1581 msdtest s1-msd fastmsd fastmsdw filewritemsd ieeetest fastieee fastieeew fast2031 fast2031w msdieeetest fastmsdi fastmsdiw; do
    "${CA65:-ca65}" --feature labels_without_colons --feature pc_assignment --feature loose_char_term \
        -o "$temporary/$name.o" "$name.a65"
    "${LD65:-ld65}" --target none -o "$temporary/$name.bin" "$temporary/$name.o"
    echo "__attribute__((unused)) static const uint8_t drivecode_$(echo $name | tr - _)[] = {" >> "$temporary/out.h"
    od -An -v -tx1 "$temporary/$name.bin" | sed 's/ \([0-9a-f][0-9a-f]\)/0x\1,/g; s/^/    /' >> "$temporary/out.h"
    echo "};" >> "$temporary/out.h"
done
mv "$temporary/out.h" "$output"

# This one can run at any page: the bytes that differ between two pages are the
# ones to change.
for page in 0300 4400; do
    "${CA65:-ca65}" -D PAGE=\$$page -l "$temporary/$page.lst" -o "$temporary/$page.o" romcheck.a65
    "${LD65:-ld65}" --target none -o "$temporary/$page.bin" "$temporary/$page.o"
done
{
    echo "/* Made by drivecode/build.sh from romcheck.a65. Do not edit."
    echo " * SPDX-License-Identifier: GPL-2.0-or-later */"
    echo "#include <stdint.h>"
    echo "static const uint8_t drivecode_romcheck[] = {"
    od -An -v -tx1 "$temporary/0300.bin" | sed 's/ \([0-9a-f][0-9a-f]\)/0x\1,/g; s/^/    /'
    echo "};"
    echo "/* Where a page number is, counted from 0. Made for page \$03. */"
    echo "static const uint8_t drivecode_romcheck_pages[] = { $(cmp -l "$temporary/0300.bin" "$temporary/4400.bin" | awk '{ printf "%d, ", $1 - 1 }')};"
    echo "enum { ROMCHECK_FIRST = 3, ROMCHECK_COUNT = 4, ROMCHECK_ANSWER = 5, ROMCHECK_FINISH = 0x$(awk '/finish:/ { print substr($1, 5) }' "$temporary/0300.lst") };"
} > ../src/drivecode_romcheck.h
