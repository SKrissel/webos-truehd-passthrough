/*
 * matpack - packs Dolby TrueHD access units into MAT frames (IEC 61937-9 layout)
 *
 * The packing algorithm (MAT codes, padding from input_timing) is a port of
 * spdif_header_truehd() from FFmpeg libavformat/spdifenc.c
 *   Copyright (c) 2009 Bartlomiej Wolowiec
 *   Copyright (c) 2010, 2020 Anssi Hannula
 *   Copyright (c) 2010 Carl Eugen Hoyos
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License as published by
 * the Free Software Foundation; either version 2.1 of the License, or (at
 * your option) any later version.
 *
 * Plain C99, no GLib/GStreamer dependency, so it can be tested natively.
 */
#ifndef MATPACK_H
#define MATPACK_H

#include <stddef.h>
#include <stdint.h>

#define MAT_PKT_OFFSET    61440   /* IEC 61937 burst repetition period in bytes (20 ms @ 48 kHz family) */
#define MAT_FRAME_SIZE    61424   /* MAT frame (payload) size in bytes */
#define MAT_BURST_HEADER  8       /* Pa Pb Pc Pd */
#define MAT_IEC_DATA_TYPE 0x16    /* IEC 61937 data type 22 = TrueHD (MAT) */

#define MATPACK_TS_NONE   (-1LL)

typedef struct {
    /* state (see FFmpeg IEC61937Context) */
    uint8_t  hd_buf[2][MAT_FRAME_SIZE];
    int      hd_buf_idx;
    int      hd_buf_filled;
    uint16_t prev_time;          /* input_timing of the last AU */
    int      prev_size;          /* previous AU size incl. MAT codes / padding accounting */
    int      samples_per_frame;  /* 40 << (ratebits & 3); 0 = no major sync seen yet */
    int      rate;               /* sampling rate from the last major sync */

    /* timestamps (nanoseconds, MATPACK_TS_NONE = unknown) */
    int64_t  last_au_ts;         /* timestamp of the previous AU (given or extrapolated) */
    int      have_last_au;
    int64_t  frame_ts;           /* PTS of the MAT frame being filled */
    int64_t  next_frame_ts;      /* carried over when an AU starts in the following frame */

    /* statistics */
    uint64_t au_in;
    uint64_t au_dropped_no_sync;
    uint64_t au_invalid;
    uint64_t timing_anomalies;
    uint64_t frames_out;
} MatPacker;

typedef struct {
    const uint8_t *frame;        /* MAT_FRAME_SIZE bytes, valid until the next push */
    int64_t        pts;          /* ns or MATPACK_TS_NONE */
    int64_t        duration;     /* ns */
} MatFrame;

/* initialise / reset (drops a partly filled frame and the timing history) */
void matpack_reset(MatPacker *p);

/* total length in bytes of the access unit starting at buf (needs >= 2 bytes), 0 if invalid */
size_t matpack_au_length(const uint8_t *buf, size_t avail);

/* Push one complete TrueHD access unit with its timestamp (ns or MATPACK_TS_NONE).
 * Returns  1 if a MAT frame was completed (filled into *out),
 *          0 if the AU was consumed without completing a frame,
 *         -1 if the AU was dropped (too short / no major sync seen yet). */
int matpack_push_au(MatPacker *p, const uint8_t *au, size_t len, int64_t ts, MatFrame *out);

/* duration of one MAT frame in ns for the current rate family (20 ms or 21.77 ms) */
int64_t matpack_frame_duration(const MatPacker *p);

/* Size of the formatted output: MAT_FRAME_SIZE, or MAT_PKT_OFFSET with IEC 61937 preamble */
size_t matpack_output_size(int iec61937);

/* Write a completed frame into dst (matpack_output_size() bytes).
 * iec61937 = 1: Pa F872, Pb 4E1F, Pc 0016, Pd 61424 (bytes), payload, 8 bytes zero padding
 * byte_swap = 1: every 16-bit word little-endian (like FFmpeg's default spdif output);
 *             0: big-endian words, i.e. the natural TrueHD/MAT byte order. */
void matpack_format(const uint8_t *frame, uint8_t *dst, int iec61937, int byte_swap);

#endif
