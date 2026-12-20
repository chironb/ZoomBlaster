#!/bin/sh
# Builds the Windows version on Linux: programs that need nothing else.
# Needs git, cmake, autoconf, automake, libtool and mingw-w64.
set -e
cd "$(dirname "$0")/.."
root=$(pwd); work="$root/build-windows"; host=x86_64-w64-mingw32
libusb_version=v1.0.27
mkdir -p "$work"
if [ ! -f "$work/libusb/lib/libusb-1.0.a" ]; then
    rm -rf "$work/libusb-source"
    git clone -q --depth 1 -b $libusb_version "${LIBUSB_GIT:-https://github.com/libusb/libusb.git}" "$work/libusb-source"
    (cd "$work/libusb-source" && NOCONFIGURE=1 ./autogen.sh \
        && ./configure --host=$host --prefix="$work/libusb" --disable-shared --enable-static \
        && make -j2 && make install)
    cp "$work/libusb-source/COPYING" "$work/libusb/COPYING"
fi
cmake -S "$root" -B "$work/cmake" -DCMAKE_SYSTEM_NAME=Windows -DCMAKE_C_COMPILER=$host-gcc \
    -DLIBUSB_ROOT="$work/libusb" -DCMAKE_BUILD_TYPE=Release
cmake --build "$work/cmake"
package="$work/ZoomBlaster"
rm -rf "$package"; mkdir -p "$package"
for program in zbimage zbfile zbdrive; do $host-strip -o "$package/$program.exe" "$work/cmake/$program.exe"; done
mkdir "$package/For VICE"
$host-strip -o "$package/For VICE/opencbm.dll" "$work/cmake/opencbm.dll"
cp "$root/README.md" "$root/LICENSE" "$root/CREDITS.md" "$package/"
cp "$work/libusb/COPYING" "$package/LICENSE-libusb.txt"
echo "Finished: $package"
