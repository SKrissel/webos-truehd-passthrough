# Build environment for the plugin: LG webOS userland, 32-bit ARM, soft-float ABI "gnueabi" + VFPv3.
# Tools only; LG's sysroot and GStreamer sources are mounted at /lg-src (see plugin/build.sh).
FROM ubuntu:22.04
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        gcc-arm-linux-gnueabi binutils-arm-linux-gnueabi \
        ninja-build pkg-config bison flex python3 python3-pip \
        libglib2.0-dev-bin file ca-certificates \
    && rm -rf /var/lib/apt/lists/*
# GStreamer 1.24 needs a newer Meson than Ubuntu 22.04 has (LG's README: meson 1.4.0)
RUN pip3 install --no-cache-dir meson==1.4.0
