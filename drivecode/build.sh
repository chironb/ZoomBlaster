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
for name in turboread1541 turbowrite1541 s1 filewrite1541 s1w; do
    "${CA65:-ca65}" --feature labels_without_colons --feature pc_assignment --feature loose_char_term \
        -o "$temporary/$name.o" "$name.a65"
    "${LD65:-ld65}" --target none -o "$temporary/$name.bin" "$temporary/$name.o"
    echo "__attribute__((unused)) static const uint8_t drivecode_$name[] = {" >> "$temporary/out.h"
    od -An -v -tx1 "$temporary/$name.bin" | sed 's/ \([0-9a-f][0-9a-f]\)/0x\1,/g; s/^/    /' >> "$temporary/out.h"
    echo "};" >> "$temporary/out.h"
done
mv "$temporary/out.h" "$output"
