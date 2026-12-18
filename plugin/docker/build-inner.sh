#!/bin/bash
# Runs INSIDE the container (see plugin/build.sh). /work = the repository, /lg-src = LG's sources
set -euo pipefail

SYSROOT=/lg-src/sysroot
GSTSRC=/lg-src/gstreamer/subprojects/gstreamer
TOP=/work/plugin
GSTB=$TOP/build/gstcore-arm
OUT=$TOP/build/arm
ARCHFLAGS="-march=armv7-a -mthumb -mfpu=vfpv3 -mfloat-abi=softfp"

export PKG_CONFIG_SYSROOT_DIR=$SYSROOT
export PKG_CONFIG_LIBDIR=$SYSROOT/usr/lib/pkgconfig
export PKG_CONFIG_PATH=

echo "== 1. libgstreamer-1.0 (LG 1.24.0) for headers and linking"
if [ ! -f "$GSTB/build.ninja" ]; then
    meson setup "$GSTB" "$GSTSRC" --cross-file "$TOP/docker/cross-lgwebos.ini" \
        --buildtype=release --prefix=/usr \
        -Dexamples=disabled -Dtests=disabled -Dbenchmarks=disabled -Dtools=disabled \
        -Dintrospection=disabled -Dnls=disabled -Ddoc=disabled -Dcheck=disabled \
        -Dlibunwind=disabled -Dlibdw=disabled -Dbash-completion=disabled \
        -Dptp-helper=disabled -Dcoretracers=disabled
fi
meson compile -C "$GSTB" gstreamer-1.0

echo "== 2. libgsttruehdmat.so"
mkdir -p "$OUT"
arm-linux-gnueabi-gcc --sysroot=$SYSROOT $ARCHFLAGS -std=gnu99 -O2 -g -fPIC -shared \
    -Wall -Wextra -Wno-unused-parameter -Werror=implicit-function-declaration \
    -I"$GSTSRC" -I"$GSTB" -I"$GSTSRC/libs" \
    -I$SYSROOT/usr/include/glib-2.0 -I$SYSROOT/usr/lib/glib-2.0/include \
    -o "$OUT/libgsttruehdmat.debug.so" \
    "$TOP/src/gsttruehdmat.c" "$TOP/src/matpack.c" "$TOP/src/inject.c" \
    -Wl,-soname,libgsttruehdmat.so -Wl,-z,defs -Wl,--as-needed \
    -L"$GSTB/gst" -lgstreamer-1.0 -L$SYSROOT/usr/lib -lgobject-2.0 -lglib-2.0
arm-linux-gnueabi-strip --strip-unneeded -o "$OUT/libgsttruehdmat.so" "$OUT/libgsttruehdmat.debug.so"

echo "== 3. Check"
file "$OUT/libgsttruehdmat.so"
arm-linux-gnueabi-readelf -h "$OUT/libgsttruehdmat.so" | grep -i flags
arm-linux-gnueabi-readelf -A "$OUT/libgsttruehdmat.so" | grep -E 'CPU_arch:|FP_arch|THUMB_ISA|VFP_args' || true
echo "-- NEEDED:"
arm-linux-gnueabi-readelf -d "$OUT/libgsttruehdmat.so" | grep NEEDED
echo "-- glibc versions:"
arm-linux-gnueabi-readelf -V "$OUT/libgsttruehdmat.so" | grep -oE 'GLIBC_[0-9.]+' | sort -uV
echo "-- undefined symbols:"
arm-linux-gnueabi-nm -D --undefined-only "$OUT/libgsttruehdmat.so" | awk '{print $2}' | tr '\n' ' '; echo
ls -l "$OUT"
