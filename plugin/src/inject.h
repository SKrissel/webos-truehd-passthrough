/*
 * inject - feeds IEC 61937-9 MAT bursts as "ES" buffers into LG's audiosink
 * (lgaudiosink), so they take the same path as the DSP's E-AC-3 ES data:
 * lgaudiosink -> bypass appsrc -> renderer bypass (queue, lipsync) -> mixer
 * BYPASS_PORT -> output_arc.  Part of TrueHD Passthrough.
 *
 * Source of the bursts: a pad probe on the sink pad of LG's audio decoder
 * (lgaudiodec), which receives our raw MAT frames (packing A) about 0.7 s before
 * they are presented.  Sink side: a pad probe on LG's audiosink chains the queued
 * bursts into the sink as soon as they are due, interleaved with lgaudiodec's
 * own PCM/metadata buffers.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License as published by
 * the Free Software Foundation; either version 2.1 of the License, or (at
 * your option) any later version.
 */
#ifndef TRUEHDMAT_INJECT_H
#define TRUEHDMAT_INJECT_H

#include <gst/gst.h>

typedef enum
{
  INJ_OFF = 0,                  /* only watch: find decoder and sink, log caps, change nothing */
  INJ_ZERO,                     /* inject 61440-byte buffers of zeros (transport test, silent) */
  INJ_MAT,                      /* inject real IEC 61937-9 MAT bursts (big-endian words) */
} InjMode;

typedef enum
{
  INJ_EARC_AUTO = 0,            /* check eARC output type if readable, else rely on the watchdog */
  INJ_EARC_YES,                 /* inject only if the eARC output type could be read and fits */
  INJ_EARC_NO,                  /* do not read the eARC output type */
} InjEarcCheck;

typedef struct
{
  InjMode mode;
  guint au_samples;             /* caps rewrite sample-number (0 = no rewrite), e.g. 960 */
  guint au_length;              /* caps rewrite au-length, e.g. 240 */
  guint lead_ms;                /* inject a burst at most this long before it is due */
  guint max_seconds;            /* stop injecting after this many seconds (0 = no limit) */
  guint watchdog_ms;            /* stop if handing one burst to the sink takes longer (0 = off) */
  InjEarcCheck earc_check;      /* gate on "Sndout EARC Outputtype": ct 6/7 and mo 0 */
  gboolean pcm_clip;            /* lift PCM timestamps before the segment start to the start */
  guint stats_seconds;          /* interval of the statistics line */
  gboolean debug;               /* log-level=debug: more log lines */
  const gchar *disable_file;    /* if this file exists, never inject (e.g. <bundle>/inject.disabled) */
} InjConfig;

#define INJ_STOP_FILE "/tmp/truehdmat-stop"   /* touch to stop injecting at once */

const gchar *inj_mode_name (InjMode m);
gboolean inj_parse_mode (const gchar * s, InjMode * out);
const gchar *inj_earc_check_name (InjEarcCheck c);
gboolean inj_parse_earc_check (const gchar * s, InjEarcCheck * out);

/* log line prefix in UTC like the kernel log: 2026-11-29T14:39:31.664Z */
gchar *inj_utc_timestamp (void);

/* packer lifecycle: start at READY->PAUSED, stop at PAUSED->READY / finalize */
void inj_start (GstElement * packer, const InjConfig * cfg, const gchar * log_file,
    gint instance);
void inj_stop (GstElement * packer);

#endif
