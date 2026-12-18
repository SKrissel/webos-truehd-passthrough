/*
 * matpack - packs Dolby TrueHD access units into MAT frames (IEC 61937-9 layout)
 *
 * Packing algorithm ported from spdif_header_truehd() in FFmpeg
 * libavformat/spdifenc.c (LGPL 2.1+):
 *   Copyright (c) 2009 Bartlomiej Wolowiec
 *   Copyright (c) 2010, 2020 Anssi Hannula
 *   Copyright (c) 2010 Carl Eugen Hoyos
 * Timestamp handling and the stand-alone API are additions for TrueHD Passthrough.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License as published by
 * the Free Software Foundation; either version 2.1 of the License, or (at
 * your option) any later version.
 */
#include "matpack.h"

#include <string.h>

static const uint8_t mat_start_code[20] = {
    0x07, 0x9E, 0x00, 0x03, 0x84, 0x01, 0x01, 0x01, 0x80, 0x00, 0x56, 0xA5, 0x3B, 0xF4, 0x81, 0x83,
    0x49, 0x80, 0x77, 0xE0,
};
static const uint8_t mat_middle_code[12] = {
    0xC3, 0xC1, 0x42, 0x49, 0x3B, 0xFA, 0x82, 0x83, 0x49, 0x80, 0x77, 0xE0,
};
static const uint8_t mat_end_code[16] = {
    0xC3, 0xC2, 0xC0, 0xC4, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x97, 0x11,
};

static const struct {
    int pos;
    int len;
    const uint8_t *code;
} mat_codes[] = {
    { 0,                                        sizeof(mat_start_code),  mat_start_code },
    { 30708,                                    sizeof(mat_middle_code), mat_middle_code },
    { MAT_FRAME_SIZE - (int)sizeof(mat_end_code), sizeof(mat_end_code),  mat_end_code },
};
#define N_MAT_CODES ((int)(sizeof(mat_codes) / sizeof(mat_codes[0])))

static inline unsigned rb16(const uint8_t *p) { return ((unsigned)p[0] << 8) | p[1]; }
static inline unsigned rb24(const uint8_t *p) { return ((unsigned)p[0] << 16) | ((unsigned)p[1] << 8) | p[2]; }

void matpack_reset(MatPacker *p)
{
    int spf = p->samples_per_frame, rate = p->rate;
    uint64_t au_in = p->au_in, dropped = p->au_dropped_no_sync, invalid = p->au_invalid;
    uint64_t anomalies = p->timing_anomalies, frames = p->frames_out;

    memset(p, 0, sizeof(*p));
    /* keep the stream parameters and statistics across a reset (seek / discont) */
    p->samples_per_frame = spf;
    p->rate = rate;
    p->au_in = au_in;
    p->au_dropped_no_sync = dropped;
    p->au_invalid = invalid;
    p->timing_anomalies = anomalies;
    p->frames_out = frames;
    p->last_au_ts = MATPACK_TS_NONE;
    p->frame_ts = MATPACK_TS_NONE;
    p->next_frame_ts = MATPACK_TS_NONE;
}

size_t matpack_au_length(const uint8_t *buf, size_t avail)
{
    size_t len;
    if (avail < 2)
        return 0;
    len = (size_t)(rb16(buf) & 0xfff) * 2;   /* access_unit_length in 16-bit words */
    return len >= 4 ? len : 0;
}

int64_t matpack_frame_duration(const MatPacker *p)
{
    /* 24 frames of 1/1200 s (48 kHz family) or 1/1102.5 s (44.1 kHz family) */
    if (p->rate && (p->rate % 44100) == 0)
        return (int64_t)24 * 1000000000LL * 2 / 2205;   /* 21768707 ns */
    return 20000000LL;
}

size_t matpack_output_size(int iec61937)
{
    return iec61937 ? MAT_PKT_OFFSET : MAT_FRAME_SIZE;
}

static void put16(uint8_t *d, unsigned v, int byte_swap)
{
    if (byte_swap) { d[0] = v & 0xff; d[1] = v >> 8; }
    else           { d[0] = v >> 8;   d[1] = v & 0xff; }
}

void matpack_format(const uint8_t *frame, uint8_t *dst, int iec61937, int byte_swap)
{
    uint8_t *d = dst;
    int i;

    if (iec61937) {
        put16(d + 0, 0xF872, byte_swap);            /* Pa */
        put16(d + 2, 0x4E1F, byte_swap);            /* Pb */
        put16(d + 4, MAT_IEC_DATA_TYPE, byte_swap); /* Pc */
        put16(d + 6, MAT_FRAME_SIZE, byte_swap);    /* Pd: length in bytes for TrueHD */
        d += MAT_BURST_HEADER;
    }
    if (byte_swap) {
        for (i = 0; i < MAT_FRAME_SIZE; i += 2) {
            d[i] = frame[i + 1];
            d[i + 1] = frame[i];
        }
    } else {
        memcpy(d, frame, MAT_FRAME_SIZE);
    }
    if (iec61937)
        memset(d + MAT_FRAME_SIZE, 0, MAT_PKT_OFFSET - MAT_BURST_HEADER - MAT_FRAME_SIZE);
}

int matpack_push_au(MatPacker *p, const uint8_t *au, size_t len, int64_t ts, MatFrame *out)
{
    uint8_t *hd_buf = p->hd_buf[p->hd_buf_idx];
    int padding_remaining = 0;
    uint16_t input_timing;
    int total_frame_size = (int)len;
    const uint8_t *dataptr = au;
    int data_remaining = (int)len;
    int have_pkt = 0;
    int next_code_idx;
    int64_t au_ts = ts;
    int64_t frame_dur;
    int first_data = 1;

    if (len < 10 || len > MAT_FRAME_SIZE / 2) {
        p->au_invalid++;
        return -1;
    }

    if (rb24(au + 4) == 0xf8726f) {
        /* major sync unit, fetch sample rate */
        int ratebits;
        if (au[7] == 0xba)
            ratebits = au[8] >> 4;
        else if (au[7] == 0xbb)
            ratebits = au[9] >> 4;
        else {
            p->au_invalid++;
            return -1;
        }
        p->samples_per_frame = 40 << (ratebits & 3);
        p->rate = ((ratebits & 8) ? 44100 : 48000) << (ratebits & 7);
    }

    input_timing = (uint16_t)rb16(au + 2);

    if (!p->samples_per_frame) {
        /* not packable before the first major sync, but keep its timing as anchor
         * so the first packed AU can be timestamped (prev_size stays 0: no padding) */
        p->au_dropped_no_sync++;
        if (au_ts == MATPACK_TS_NONE && p->have_last_au && p->last_au_ts != MATPACK_TS_NONE) {
            /* rate unknown yet: assume 48 kHz for the anchor; corrected by later timestamps */
            uint16_t d = (uint16_t)(input_timing - p->prev_time);
            au_ts = p->last_au_ts + (int64_t)d * 1000000000LL / 48000;
        }
        p->prev_time = input_timing;
        p->last_au_ts = au_ts;
        p->have_last_au = 1;
        return -1;
    }
    p->au_in++;
    frame_dur = matpack_frame_duration(p);

    /* timestamp of this AU: given, or extrapolated from the previous AU via input_timing */
    if (au_ts == MATPACK_TS_NONE && p->have_last_au && p->last_au_ts != MATPACK_TS_NONE && p->rate) {
        uint16_t d = (uint16_t)(input_timing - p->prev_time);
        au_ts = p->last_au_ts + (int64_t)d * 1000000000LL / p->rate;
    }

    if (p->prev_size) {
        uint16_t delta_samples = (uint16_t)(input_timing - p->prev_time);
        /* 2560 bytes per 1/1200 s (48 kHz family) resp. 1/1102.5 s (44.1 kHz family) */
        int delta_bytes = delta_samples * 2560 / p->samples_per_frame;

        /* padding needed before this frame */
        padding_remaining = delta_bytes - p->prev_size;

        if (padding_remaining < 0 || padding_remaining >= MAT_FRAME_SIZE / 2) {
            p->timing_anomalies++;
            padding_remaining = 0;
        }
    }

    for (next_code_idx = 0; next_code_idx < N_MAT_CODES; next_code_idx++)
        if (p->hd_buf_filled <= mat_codes[next_code_idx].pos)
            break;

    if (next_code_idx >= N_MAT_CODES)
        return -1; /* cannot happen: hd_buf_filled < MAT_FRAME_SIZE */

    while (padding_remaining || data_remaining ||
           mat_codes[next_code_idx].pos == p->hd_buf_filled) {

        if (mat_codes[next_code_idx].pos == p->hd_buf_filled) {
            /* time to insert MAT code */
            int code_len = mat_codes[next_code_idx].len;
            int code_len_remaining = code_len;
            memcpy(hd_buf + mat_codes[next_code_idx].pos, mat_codes[next_code_idx].code, code_len);
            p->hd_buf_filled += code_len;

            next_code_idx++;
            if (next_code_idx == N_MAT_CODES) {
                next_code_idx = 0;

                /* this was the last code, move to the next MAT frame */
                have_pkt = 1;
                out->frame = hd_buf;
                out->pts = p->frame_ts;
                out->duration = frame_dur;
                p->frame_ts = MATPACK_TS_NONE;
                p->hd_buf_idx ^= 1;
                hd_buf = p->hd_buf[p->hd_buf_idx];
                p->hd_buf_filled = 0;

                /* inter-frame gap has to be counted as well, add it */
                code_len_remaining += MAT_PKT_OFFSET - MAT_FRAME_SIZE;
            }

            if (padding_remaining) {
                /* consider the MAT code as padding */
                int counted_as_padding = padding_remaining < code_len_remaining ?
                                         padding_remaining : code_len_remaining;
                padding_remaining -= counted_as_padding;
                code_len_remaining -= counted_as_padding;
            }
            /* count the remainder of the code as part of frame size */
            if (code_len_remaining)
                total_frame_size += code_len_remaining;
        }

        if (padding_remaining) {
            int room = mat_codes[next_code_idx].pos - p->hd_buf_filled;
            int padding_to_insert = room < padding_remaining ? room : padding_remaining;

            memset(hd_buf + p->hd_buf_filled, 0, padding_to_insert);
            p->hd_buf_filled += padding_to_insert;
            padding_remaining -= padding_to_insert;

            if (padding_remaining)
                continue; /* time to insert MAT code */
        }

        if (data_remaining) {
            int room = mat_codes[next_code_idx].pos - p->hd_buf_filled;
            int data_to_insert = room < data_remaining ? room : data_remaining;

            if (first_data) {
                /* the AU starts here: derive the PTS of the frame it starts in, if still unknown */
                first_data = 0;
                if (p->frame_ts == MATPACK_TS_NONE && au_ts != MATPACK_TS_NONE) {
                    p->frame_ts = au_ts - (int64_t)p->hd_buf_filled * frame_dur / MAT_PKT_OFFSET;
                    if (p->frame_ts < 0)
                        p->frame_ts = 0;
                }
            }
            memcpy(hd_buf + p->hd_buf_filled, dataptr, data_to_insert);
            p->hd_buf_filled += data_to_insert;
            dataptr += data_to_insert;
            data_remaining -= data_to_insert;
        }
    }

    p->prev_size = total_frame_size;
    p->prev_time = input_timing;
    p->last_au_ts = au_ts;
    p->have_last_au = 1;

    if (!have_pkt)
        return 0;

    /* no AU with a timestamp started in that frame: continue from the previous frame;
     * small deviations (< 2 ms, rounding of the AU start offset) are smoothed away */
    if (p->next_frame_ts != MATPACK_TS_NONE) {
        int64_t dev = out->pts - p->next_frame_ts;
        if (out->pts == MATPACK_TS_NONE || (dev > -2000000LL && dev < 2000000LL))
            out->pts = p->next_frame_ts;
    }
    p->next_frame_ts = out->pts == MATPACK_TS_NONE ? MATPACK_TS_NONE : out->pts + out->duration;
    p->frames_out++;
    return 1;
}
