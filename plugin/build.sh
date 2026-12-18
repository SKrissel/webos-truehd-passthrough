#!/bin/bash
# Builds plugin/build/arm/libgsttruehdmat.so for the TV in a Docker container.
#   LG_SRC=/path/to/lg-src plugin/build.sh
# LG_SRC must contain, from LG's open source release for the TV (opensource.lge.com):
#   sysroot/                          the "lib32-recipe-sysroot-gstcore" sysroot (glibc 2.35, glib 2.72)
#   gstreamer/subprojects/gstreamer/  LG's GStreamer 1.24 sources
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
IMG=truehd-passthrough-build:1
: "${LG_SRC:?set LG_SRC to the folder with sysroot/ and gstreamer/ (see the comment in this file)}"
LG_SRC=$(cd "$LG_SRC" && pwd)
[ -d "$LG_SRC/sysroot/usr/lib" ] || { echo "missing: $LG_SRC/sysroot"; exit 1; }
[ -f "$LG_SRC/gstreamer/subprojects/gstreamer/meson.build" ] || { echo "missing: $LG_SRC/gstreamer"; exit 1; }
docker image inspect $IMG > /dev/null 2>&1 || docker build -t $IMG -f "$HERE/docker/Dockerfile" "$HERE/docker"
docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp -v "$(dirname "$HERE")":/work -v "$LG_SRC":/lg-src:ro -w /work $IMG \
    bash /work/plugin/docker/build-inner.sh
