#!/bin/bash
# Tests the plugin natively on x86 with GStreamer 1.24 in a Docker container.
#   SAMPLE=/path/to/truehd.thd plugin/test.sh
# SAMPLE: a raw TrueHD (Atmos) stream at 48 kHz, ideally 5 to 20 s long, for example extracted with
#   mkvextract film.mkv tracks 1:truehd.thd
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
IMG=truehd-passthrough-test-x86:1
: "${SAMPLE:?set SAMPLE to a raw TrueHD file (see the comment in this file)}"
SAMPLE=$(cd "$(dirname "$SAMPLE")" && pwd)/$(basename "$SAMPLE")
docker image inspect $IMG > /dev/null 2>&1 || docker build -t $IMG -f "$HERE/docker/Dockerfile.test-x86" "$HERE/docker"
run() { docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp -v "$(dirname "$HERE")":/work:ro -v "$SAMPLE":/samples/truehd.thd:ro -w /tmp $IMG bash "/work/plugin/test/$1"; }
run run-x86-tests.sh && run run-inject-tests.sh
