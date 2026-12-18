/*
 * inject - see inject.h.
 *
 * Facts this relies on (from the TV's binaries, logs and a DD+ dump):
 *  - lgaudiosink routes buffers with mini-object flag 0x200000 ("ES") to its
 *    bypass appsrc (lgao_feed, LGAO_DATA_ES); buffers > 64 KiB would be split.
 *  - the DSP's own E-AC-3 ES buffers are IEC 61937 bursts with big-endian 16-bit
 *    words (bytes F8 72 4E 1F, Pc, Pd, payload in natural order, zero padding),
 *    so MAT bursts are written the same way: Pa F872 Pb 4E1F Pc 0016 Pd 61424.
 *  - lgaudiosink takes sample-number / au-length from the caps (lgao_set_audio_info);
 *    the DSP reports -1 for MAT, so they are rewritten (960 / 240 = 4 x 240).
 *  - lgaudiodec sometimes loses codec-str=mat in the caps (its PCM and ES first events
 *    race; if the ES one comes first, the PCM one clears the name). lgaudiosink then
 *    announces the bypass with an empty codec, which the kernel would not treat as MAT.
 *    Caps with codec=22 (LGADEC MAT), es, 8ch/192k but no codec-str get codec-str=mat.
 *  - every start begins with placeholder caps (DUMMY=1, or S8 without codec fields); they
 *    pause the injection but keep the queue (rev 3 cleared it -> the first 5 bursts were
 *    lost); real non-MAT caps clear it.
 *  - with DD+ the ES buffers reach lgaudiosink ~150 ms after their PTS and play
 *    fine, so being somewhat late is normal: bursts are never dropped for being
 *    late (only when hopelessly behind, > 2 s), they are injected to catch up.
 *  - lgaudiodec feeds the DSP ~0.74 s ahead of playback, so its sink pad is a good
 *    place to take the frames from (the packer itself may run >10 s ahead).
 *  - the kernel connects the renderer bypass to the eARC output only when the
 *    ALSA control "Sndout EARC Outputtype" says ct 6 (TrueHD) or 7 (MAT2PCM) and
 *    mo 0 (no mixing); otherwise bursts are not injected (rev 3).
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License as published by
 * the Free Software Foundation; either version 2.1 of the License, or (at
 * your option) any later version.
 */
#include "inject.h"
#include "matpack.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <sound/asound.h>

#define LG_FLAG_ES        0x200000      /* lgaudiodec/lgaudiosink: ES (bitstream) data */
#define INJ_QUEUE_MAX     500   /* bursts = 10 s */
#define INJ_RUNAWAY_LATE  (2 * GST_SECOND)
#define INJ_MAX_PER_CALL  16
#define EARC_CTL_NAME     "Sndout EARC Outputtype"     /* st, ct, cn, sr, mo */
#define EARC_CHECK_EVERY  (2 * G_USEC_PER_SEC)
#define SINK_FACTORY      "audiosink"
#define SINK_PLUGIN       "lgaudiosink"
#define DEC_PLUGIN        "lgaudiodec"
#define MAX_DECODERS      4

typedef struct
{
  GstClockTime rt;              /* running time (decoder input segment) */
  GstClockTime dur;
  GstBuffer *buf;
} Burst;

typedef struct
{
  GstElement *e;
  GstPad *pad;
  gulong probe_id;
  GstSegment seg;
  gboolean seg_ok;
  gboolean caps_ok;
  gboolean size_warned;
} DecWatch;

static struct
{
  GMutex lock;
  GstElement *owner;            /* packer, not reffed (inj_stop is called before it dies) */
  InjConfig cfg;
  gchar *log_file;
  gchar *state_file;            /* small key=value summary of the playback, for the app */
  gint instance;

  GstBin *top;
  gulong added_id;
  GstElement *sink;
  GstPad *pad;
  gulong probe_id;
  DecWatch dec[MAX_DECODERS];
  guint n_dec;

  GQueue q;
  GstSegment sink_seg;
  gboolean sink_seg_ok;
  gboolean caps_ok;
  gboolean stopped;
  gboolean flow_err;
  gboolean discont;
  gint64 first_inject_mono;
  gint64 last_stop_check;
  gint64 last_inject_mono;
  gint64 last_state_mono;
  gchar *first_inject_utc;
  gboolean atmos;               /* the sink caps say atmos=true */
  const gchar *problem;         /* for the app: NULL, "decoded" (the TV decodes TrueHD itself, no
                                 * passthrough), "watchdog" (injection stopped, silent) */
  guint gated_run;              /* bursts dropped by the eARC gate since the last injection */

  guint64 captured, injected, dropped_runaway, dropped_overflow, dropped_noseg,
      dropped_size, chain_errors, gated, watchdog_hits, paused_handovers, pcm_clipped;
  gboolean pcm_clip_logged;     /* per segment */
  gint64 last_stats_mono;
  /* eARC gate */
  gint earc_state;              /* 0 unknown, 1 fits, 2 does not fit, 3 not readable */
  gint64 earc_last_mono;
  gint earc_vals[5];
  /* diagnostics, reset with every stats line */
  GstClockTimeDiff lag_min, lag_max;    /* now - rt at injection (positive = late) */
  GstClockTimeDiff ahead_min, ahead_max;        /* rt - now at capture */
  gint64 gap_max_us;            /* longest wall-clock pause between two injections */
  guint catchup_calls;          /* probe calls that injected 3 or more bursts */
  guint q_max;
  gint64 chain_max_us;          /* longest single hand-over to the sink */
  GstCaps *caps_resend;         /* rewritten caps to send from the streaming thread */
  gchar *sink_caps_why;         /* why the last sink caps were not usable (for the warning) */
  gint64 first_capture_mono;
  gboolean nocaps_warned;
} inj;

static GPrivate inj_busy;       /* set while we chain our own buffer into the sink */

/* ------------------------------------------------------------------------- */

const gchar *
inj_mode_name (InjMode m)
{
  switch (m) {
    case INJ_ZERO:
      return "zero";
    case INJ_MAT:
      return "mat";
    default:
      return "off";
  }
}

gboolean
inj_parse_mode (const gchar * s, InjMode * out)
{
  if (!g_ascii_strcasecmp (s, "off") || !g_ascii_strcasecmp (s, "0")) {
    *out = INJ_OFF;
    return TRUE;
  }
  if (!g_ascii_strcasecmp (s, "zero")) {
    *out = INJ_ZERO;
    return TRUE;
  }
  if (!g_ascii_strcasecmp (s, "mat")) {
    *out = INJ_MAT;
    return TRUE;
  }
  return FALSE;
}

const gchar *
inj_earc_check_name (InjEarcCheck c)
{
  switch (c) {
    case INJ_EARC_YES:
      return "yes";
    case INJ_EARC_NO:
      return "no";
    default:
      return "auto";
  }
}

gboolean
inj_parse_earc_check (const gchar * s, InjEarcCheck * out)
{
  if (!g_ascii_strcasecmp (s, "auto")) {
    *out = INJ_EARC_AUTO;
    return TRUE;
  }
  if (!g_ascii_strcasecmp (s, "yes") || !g_ascii_strcasecmp (s, "1")) {
    *out = INJ_EARC_YES;
    return TRUE;
  }
  if (!g_ascii_strcasecmp (s, "no") || !g_ascii_strcasecmp (s, "0")) {
    *out = INJ_EARC_NO;
    return TRUE;
  }
  return FALSE;
}

gchar *
inj_utc_timestamp (void)
{
  GDateTime *now = g_date_time_new_now_utc ();
  gchar *d = g_date_time_format (now, "%Y-%m-%dT%H:%M:%S");
  gchar *r = g_strdup_printf ("%s.%03dZ", d, g_date_time_get_microsecond (now) / 1000);
  g_free (d);
  g_date_time_unref (now);
  return r;
}

/* log line into the packer's status log (caller may hold inj.lock) */
static void
ilog (const gchar * fmt, ...)
{
  va_list ap;
  gchar *msg;
  FILE *f;

  va_start (ap, fmt);
  msg = g_strdup_vprintf (fmt, ap);
  va_end (ap);
  GST_INFO ("inject: %s", msg);
  if (inj.log_file && *inj.log_file && g_strcmp0 (inj.log_file, "none")) {
    f = fopen (inj.log_file, "a");
    if (f) {
      gchar *ts = inj_utc_timestamp ();
      fprintf (f, "%s [pid %d #%d] inject: %s\n", ts, (int) getpid (), inj.instance, msg);
      fclose (f);
      g_free (ts);
    }
  }
  g_free (msg);
}

static void
reset_diag_locked (void)
{
  inj.lag_min = G_MAXINT64;
  inj.lag_max = G_MININT64;
  inj.ahead_min = G_MAXINT64;
  inj.ahead_max = G_MININT64;
  inj.gap_max_us = 0;
  inj.catchup_calls = 0;
  inj.q_max = inj.q.length;
  inj.chain_max_us = 0;
}

/* State file for the app: rewritten at most once per second while injecting, when a problem
 * starts or ends, and at the end (an app cannot rely on the stats lines: they come every 60 s,
 * and the player process often stays alive after a film is stopped). Only playbacks that
 * injected anything or have a problem write it. */
static void
write_state_locked (gboolean ended)
{
  gchar *txt;

  if (!inj.state_file || (!inj.injected && !inj.problem))
    return;
  txt = g_strdup_printf ("pid=%d\ninstance=%d\nstart=%s\nseconds=%" G_GUINT64_FORMAT
      "\natmos=%d\nlost=%" G_GUINT64_FORMAT "\nproblem=%s\nupdated=%" G_GINT64_FORMAT
      "\nended=%d\n",
      (int) getpid (), inj.instance, inj.first_inject_utc ? inj.first_inject_utc : "",
      inj.injected / 50, inj.atmos ? 1 : 0, inj.dropped_runaway + inj.dropped_overflow
      + inj.chain_errors + inj.watchdog_hits, inj.problem ? inj.problem : "",
      g_get_real_time () / G_USEC_PER_SEC, ended ? 1 : 0);
  g_file_set_contents (inj.state_file, txt, -1, NULL);
  g_free (txt);
  inj.last_state_mono = g_get_monotonic_time ();
}

#define MS(x) ((x) == G_MAXINT64 || (x) == G_MININT64 ? 0.0 : (double) (x) / GST_MSECOND)

static void
log_stats_locked (const gchar * why)
{
  ilog ("stats (%s): mode=%s captured=%" G_GUINT64_FORMAT " injected=%" G_GUINT64_FORMAT
      " runaway=%" G_GUINT64_FORMAT " overflow=%" G_GUINT64_FORMAT " noseg=%" G_GUINT64_FORMAT
      " badsize=%" G_GUINT64_FORMAT " chain_errors=%" G_GUINT64_FORMAT " queue=%u (max %u)"
      " lag=%.0f..%.0f ms ahead_at_capture=%.0f..%.0f ms max_pause=%.0f ms catchup_calls=%u"
      " max_handover=%.0f ms gated=%" G_GUINT64_FORMAT " watchdog=%" G_GUINT64_FORMAT
      " earc=%s caps_ok=%d stopped=%d", why, inj_mode_name (inj.cfg.mode), inj.captured,
      inj.injected, inj.dropped_runaway, inj.dropped_overflow, inj.dropped_noseg,
      inj.dropped_size, inj.chain_errors, inj.q.length, inj.q_max, MS (inj.lag_min),
      MS (inj.lag_max), MS (inj.ahead_min), MS (inj.ahead_max), inj.gap_max_us / 1000.0,
      inj.catchup_calls, inj.chain_max_us / 1000.0, inj.gated, inj.watchdog_hits,
      inj.earc_state == 1 ? "fits" : inj.earc_state == 2 ? "no" :
      inj.earc_state == 3 ? "unreadable" : "unknown", inj.caps_ok, inj.stopped);
  reset_diag_locked ();
  inj.last_stats_mono = g_get_monotonic_time ();
}

static void
clear_queue_locked (void)
{
  Burst *b;
  while ((b = g_queue_pop_head (&inj.q))) {
    gst_buffer_unref (b->buf);
    g_free (b);
  }
}

/* running time "now" of the sink, or GST_CLOCK_TIME_NONE when not PLAYING */
static GstClockTime
sink_now_locked (void)
{
  GstClock *clock = NULL;
  GstClockTime base, now = GST_CLOCK_TIME_NONE;
  GstState state;

  if (!inj.sink)
    return GST_CLOCK_TIME_NONE;
  GST_OBJECT_LOCK (inj.sink);
  state = GST_STATE (inj.sink);
  if (GST_ELEMENT_CLOCK (inj.sink))
    clock = gst_object_ref (GST_ELEMENT_CLOCK (inj.sink));
  base = GST_ELEMENT_CAST (inj.sink)->base_time;
  GST_OBJECT_UNLOCK (inj.sink);
  if (clock) {
    if (state == GST_STATE_PLAYING) {
      GstClockTime t = gst_clock_get_time (clock);
      if (GST_CLOCK_TIME_IS_VALID (t) && t >= base)
        now = t - base;
    }
    gst_object_unref (clock);
  }
  return now;
}

/* ------------------------------------------------------------------------- */
/* eARC output type (ALSA control of LG's sound driver)                       */

/* read st, ct, cn, sr, mo; returns 0 or -errno.  TRUEHDMAT_EARC_FAKE="st ct cn sr mo"
 * replaces the device for PC tests. */
static gint
earc_read (gint v[5])
{
  const gchar *fake = g_getenv ("TRUEHDMAT_EARC_FAKE");
  gint card, err = -ENOENT;

  if (fake) {
    gchar **f = g_strsplit (fake, " ", 5);
    gint i;
    if (g_strv_length (f) != 5) {
      g_strfreev (f);
      return -EINVAL;
    }
    for (i = 0; i < 5; i++)
      v[i] = (gint) g_ascii_strtoll (f[i], NULL, 10);
    g_strfreev (f);
    return 0;
  }
  for (card = 0; card < 8; card++) {
    struct snd_ctl_elem_value val;
    gchar path[32];
    gint fd, i;

    g_snprintf (path, sizeof (path), "/dev/snd/controlC%d", card);
    fd = open (path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
      if (errno != ENOENT)
        err = -errno;
      continue;
    }
    memset (&val, 0, sizeof (val));
    val.id.iface = SNDRV_CTL_ELEM_IFACE_MIXER;
    g_strlcpy ((gchar *) val.id.name, EARC_CTL_NAME, sizeof (val.id.name));
    if (ioctl (fd, SNDRV_CTL_IOCTL_ELEM_READ, &val) == 0) {
      close (fd);
      for (i = 0; i < 5; i++)
        v[i] = (gint) val.value.integer.value[i];
      return 0;
    }
    if (err == -ENOENT)
      err = -errno;
    close (fd);
  }
  return err;
}

/* decide whether bursts may be handed to the sink now (called with inj.lock) */
static gboolean
earc_allows_locked (gint64 mono)
{
  gint v[5], r, state;

  if (inj.cfg.earc_check == INJ_EARC_NO)
    return TRUE;
  if (inj.earc_state != 0 && mono - inj.earc_last_mono < EARC_CHECK_EVERY)
    return inj.earc_state == 1 || (inj.earc_state == 3 && inj.cfg.earc_check == INJ_EARC_AUTO);
  inj.earc_last_mono = mono;
  r = earc_read (v);
  if (r < 0)
    state = 3;
  else
    state = (v[4] == 0 && (v[1] == 6 || v[1] == 7)) ? 1 : 2;
  if (state != inj.earc_state || (inj.cfg.debug && state != 3)
      || (state != 3 && memcmp (v, inj.earc_vals, sizeof (v)))) {
    if (state == 3)
      ilog ("eARC output type not readable (%s): %s", g_strerror (-r),
          inj.cfg.earc_check == INJ_EARC_YES ? "no injection (inject-earc-check=yes)" :
          "injecting anyway, only the watchdog protects (inject-earc-check=auto)");
    else
      ilog ("eARC output type st(%d) ct(%d) cn(%d) sr(%d) mo(%d): %s", v[0], v[1], v[2], v[3],
          v[4], state == 1 ? "bypass to eARC, injection allowed" :
          "no bypass to eARC (needs ct 6/7 and mo 0), bursts are dropped");
  }
  if (state != 3)
    memcpy (inj.earc_vals, v, sizeof (v));
  if (state != inj.earc_state && inj.earc_state == 2 && state == 1)
    inj.discont = TRUE;
  inj.earc_state = state;
  return state == 1 || (state == 3 && inj.cfg.earc_check == INJ_EARC_AUTO);
}

/* ------------------------------------------------------------------------- */
/* finding LG's audiosink and audio decoder                                   */

static gboolean
factory_is (GstElement * e, const gchar * env, const gchar * factory, const gchar * plugin)
{
  GstElementFactory *f = gst_element_get_factory (e);
  const gchar *want = g_getenv (env);   /* PC tests only */
  const gchar *name, *pl;

  if (!f)
    return FALSE;
  name = gst_plugin_feature_get_name (GST_PLUGIN_FEATURE (f));
  if (want && *want)
    return !g_strcmp0 (name, want);
  pl = gst_plugin_feature_get_plugin_name (GST_PLUGIN_FEATURE (f));
  return (!factory || !g_strcmp0 (name, factory)) && !g_strcmp0 (pl, plugin);
}

static gboolean
is_target_sink (GstElement * e)
{
  return factory_is (e, "TRUEHDMAT_INJECT_FACTORY", SINK_FACTORY, SINK_PLUGIN);
}

static gboolean
is_target_decoder (GstElement * e)
{
  return factory_is (e, "TRUEHDMAT_INJECT_DECODER", NULL, DEC_PLUGIN);
}

static GstPadProbeReturn sink_probe (GstPad * pad, GstPadProbeInfo * info, gpointer u);
static GstCaps *eval_sink_caps (GstCaps * caps, gboolean * ok_out, const InjConfig * cfg,
    gchar ** why);
static gboolean caps_are_dummy (GstCaps * caps);
static GstPadProbeReturn dec_probe (GstPad * pad, GstPadProbeInfo * info, gpointer u);

static void
attach_sink_locked (GstElement * e)
{
  GstPad *pad;
  GstCaps *cur;

  if (inj.sink || !inj.owner)
    return;
  pad = gst_element_get_static_pad (e, "sink");
  if (!pad) {
    ilog ("%s has no sink pad, not attached", GST_ELEMENT_NAME (e));
    return;
  }
  inj.sink = gst_object_ref (e);
  inj.pad = pad;
  inj.probe_id = gst_pad_add_probe (pad, GST_PAD_PROBE_TYPE_BUFFER |
      GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM | GST_PAD_PROBE_TYPE_EVENT_FLUSH,
      sink_probe, NULL, NULL);
  ilog ("attached to sink %s (pad probe on %s:sink)", GST_ELEMENT_NAME (e),
      GST_ELEMENT_NAME (e));
  cur = gst_pad_get_current_caps (pad);
  if (cur && caps_are_dummy (cur)) {
    gst_caps_unref (cur);
    cur = NULL;
  }
  if (cur) {
    gboolean ok;
    gchar *s = gst_caps_to_string (cur);
    gchar *why = NULL;
    GstCaps *nc = eval_sink_caps (cur, &ok, &inj.cfg, &why);
    inj.caps_ok = ok;
    g_free (inj.sink_caps_why);
    inj.sink_caps_why = why;
    ilog ("sink already has caps (%s)%s: %s", ok ? "MAT ES 8ch/192k" : "not MAT ES 8ch/192k",
        nc ? ", caps rewritten (sent from the streaming thread)" : "", s);
    g_free (s);
    if (inj.caps_resend)
      gst_caps_unref (inj.caps_resend);
    inj.caps_resend = nc;
    gst_caps_unref (cur);
  }
}

static void
attach_decoder_locked (GstElement * e)
{
  GstPad *pad;
  DecWatch *d;
  guint i;

  if (!inj.owner)
    return;
  for (i = 0; i < inj.n_dec; i++)
    if (inj.dec[i].e == e)
      return;
  if (inj.n_dec >= MAX_DECODERS) {
    ilog ("too many decoders, %s not watched", GST_ELEMENT_NAME (e));
    return;
  }
  pad = gst_element_get_static_pad (e, "sink");
  if (!pad)
    return;
  d = &inj.dec[inj.n_dec++];
  memset (d, 0, sizeof (*d));
  d->e = gst_object_ref (e);
  d->pad = pad;
  d->probe_id = gst_pad_add_probe (pad, GST_PAD_PROBE_TYPE_BUFFER |
      GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM | GST_PAD_PROBE_TYPE_EVENT_FLUSH,
      dec_probe, d, NULL);
  ilog ("attached to decoder %s (frames are taken from %s:sink)", GST_ELEMENT_NAME (e),
      GST_ELEMENT_NAME (e));
}

static void
consider_element_locked (GstElement * e)
{
  if (is_target_sink (e))
    attach_sink_locked (e);
  else if (is_target_decoder (e))
    attach_decoder_locked (e);
}

static void
on_deep_element_added (GstBin * bin, GstBin * sub_bin, GstElement * e, gpointer u)
{
  if (!is_target_sink (e) && !is_target_decoder (e))
    return;
  g_mutex_lock (&inj.lock);
  consider_element_locked (e);
  g_mutex_unlock (&inj.lock);
}

static GList *
find_existing (GstBin * top)
{
  GstIterator *it = gst_bin_iterate_recurse (top);
  GValue v = G_VALUE_INIT;
  GList *found = NULL;
  gboolean done = FALSE;

  while (!done) {
    switch (gst_iterator_next (it, &v)) {
      case GST_ITERATOR_OK:{
        GstElement *e = g_value_get_object (&v);
        if (is_target_sink (e) || is_target_decoder (e))
          found = g_list_prepend (found, gst_object_ref (e));
        g_value_reset (&v);
        break;
      }
      case GST_ITERATOR_RESYNC:
        g_list_free_full (found, gst_object_unref);
        found = NULL;
        gst_iterator_resync (it);
        break;
      default:
        done = TRUE;
        break;
    }
  }
  g_value_unset (&v);
  gst_iterator_free (it);
  return found;
}

/* ------------------------------------------------------------------------- */
/* decoder side: take the raw MAT frames                                      */

static void
dec_caps (DecWatch * d, GstEvent * ev)
{
  GstCaps *caps;
  const GstStructure *s;
  const gchar *name, *al, *pk, *bo;
  gboolean ok = FALSE;
  gchar *str;

  gst_event_parse_caps (ev, &caps);
  if (caps && gst_caps_get_size (caps) > 0) {
    s = gst_caps_get_structure (caps, 0);
    name = gst_structure_get_name (s);
    al = gst_structure_get_string (s, "alignment");
    pk = gst_structure_get_string (s, "mat-packing");
    bo = gst_structure_get_string (s, "mat-byte-order");
    ok = (!g_strcmp0 (name, "audio/x-truehd") || !g_strcmp0 (name, "audio/x-true-hd"))
        && !g_strcmp0 (al, "mat") && !g_strcmp0 (pk, "mat") && !g_strcmp0 (bo, "be");
  }
  g_mutex_lock (&inj.lock);
  d->caps_ok = ok;
  if (!ok && inj.q.length) {
    ilog ("decoder caps changed: %u queued bursts dropped", inj.q.length);
    clear_queue_locked ();
    inj.discont = TRUE;
  }
  str = caps ? gst_caps_to_string (caps) : g_strdup ("(none)");
  ilog ("decoder %s input caps (%s): %s", GST_ELEMENT_NAME (d->e),
      ok ? "raw MAT big-endian, frames usable" : "not raw MAT, frames not used", str);
  g_free (str);
  g_mutex_unlock (&inj.lock);
}

static void
dec_capture (DecWatch * d, GstBuffer * in)
{
  InjMode mode;
  GstClockTime rt, now, dur;
  GstMapInfo im, om;
  GstBuffer *buf;
  Burst *b;

  g_mutex_lock (&inj.lock);
  if (!inj.owner || inj.cfg.mode == INJ_OFF || inj.stopped || !d->caps_ok) {
    g_mutex_unlock (&inj.lock);
    return;
  }
  if (gst_buffer_get_size (in) != MAT_FRAME_SIZE) {
    inj.dropped_size++;
    if (!d->size_warned) {
      d->size_warned = TRUE;
      ilog ("decoder input buffer of %" G_GSIZE_FORMAT " bytes, expected %d: not used "
          "(max-buffer-size must be 0)", gst_buffer_get_size (in), MAT_FRAME_SIZE);
    }
    g_mutex_unlock (&inj.lock);
    return;
  }
  rt = GST_CLOCK_TIME_NONE;
  if (d->seg_ok && GST_BUFFER_PTS_IS_VALID (in))
    rt = gst_segment_to_running_time (&d->seg, GST_FORMAT_TIME, GST_BUFFER_PTS (in));
  if (!GST_CLOCK_TIME_IS_VALID (rt)) {
    inj.dropped_noseg++;
    g_mutex_unlock (&inj.lock);
    return;
  }
  mode = inj.cfg.mode;
  if (!inj.first_capture_mono)
    inj.first_capture_mono = g_get_monotonic_time ();
  else if (!inj.caps_ok && !inj.nocaps_warned
      && g_get_monotonic_time () - inj.first_capture_mono > 3 * G_USEC_PER_SEC) {
    inj.nocaps_warned = TRUE;
    ilog ("WARNING: the decoder gets raw MAT for 3 s, but the audio sink has %s -> no "
        "injection, TrueHD stays silent", inj.sink_caps_why ? inj.sink_caps_why :
        (inj.sink ? "no usable caps yet" : "not been found"));
  }
  now = sink_now_locked ();
  if (GST_CLOCK_TIME_IS_VALID (now)) {
    GstClockTimeDiff ahead = GST_CLOCK_DIFF (now, rt);
    inj.ahead_min = MIN (inj.ahead_min, ahead);
    inj.ahead_max = MAX (inj.ahead_max, ahead);
  }
  g_mutex_unlock (&inj.lock);

  dur = GST_BUFFER_DURATION_IS_VALID (in) ? GST_BUFFER_DURATION (in) : 20 * GST_MSECOND;
  buf = gst_buffer_new_allocate (NULL, MAT_PKT_OFFSET, NULL);
  if (!buf)
    return;
  if (!gst_buffer_map (buf, &om, GST_MAP_WRITE)) {
    gst_buffer_unref (buf);
    return;
  }
  if (mode == INJ_MAT && gst_buffer_map (in, &im, GST_MAP_READ)) {
    matpack_format (im.data, om.data, 1, 0);    /* IEC 61937, big-endian words */
    gst_buffer_unmap (in, &im);
  } else
    memset (om.data, 0, om.size);
  gst_buffer_unmap (buf, &om);

  b = g_new0 (Burst, 1);
  b->rt = rt;
  b->dur = dur;
  b->buf = buf;

  g_mutex_lock (&inj.lock);
  if (!inj.owner) {
    g_mutex_unlock (&inj.lock);
    gst_buffer_unref (buf);
    g_free (b);
    return;
  }
  if (inj.q.length >= INJ_QUEUE_MAX) {
    /* keep the bursts that are due first; drop this (newest) one */
    inj.dropped_overflow++;
    if (inj.dropped_overflow == 1 || inj.dropped_overflow % 100 == 0)
      ilog ("queue full (%d bursts), newest dropped (%" G_GUINT64_FORMAT " so far)",
          INJ_QUEUE_MAX, inj.dropped_overflow);
    g_mutex_unlock (&inj.lock);
    gst_buffer_unref (buf);
    g_free (b);
    return;
  }
  g_queue_push_tail (&inj.q, b);
  inj.captured++;
  inj.q_max = MAX (inj.q_max, inj.q.length);
  g_mutex_unlock (&inj.lock);
}

static GstPadProbeReturn
dec_probe (GstPad * pad, GstPadProbeInfo * info, gpointer u)
{
  DecWatch *d = u;

  if (info->type & (GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM | GST_PAD_PROBE_TYPE_EVENT_FLUSH)) {
    GstEvent *ev = GST_PAD_PROBE_INFO_EVENT (info);
    switch (GST_EVENT_TYPE (ev)) {
      case GST_EVENT_CAPS:
        dec_caps (d, ev);
        break;
      case GST_EVENT_SEGMENT:
        g_mutex_lock (&inj.lock);
        gst_event_copy_segment (ev, &d->seg);
        d->seg_ok = (d->seg.format == GST_FORMAT_TIME);
        g_mutex_unlock (&inj.lock);
        break;
      case GST_EVENT_FLUSH_STOP:
        g_mutex_lock (&inj.lock);
        d->seg_ok = FALSE;
        if (inj.q.length)
          ilog ("flush at decoder: %u queued bursts dropped", inj.q.length);
        clear_queue_locked ();
        inj.discont = TRUE;
        g_mutex_unlock (&inj.lock);
        break;
      default:
        break;
    }
    return GST_PAD_PROBE_OK;
  }
  if (info->type & GST_PAD_PROBE_TYPE_BUFFER)
    dec_capture (d, GST_PAD_PROBE_INFO_BUFFER (info));
  return GST_PAD_PROBE_OK;
}

/* ------------------------------------------------------------------------- */
/* sink side                                                                  */

#define LGADEC_CODEC_MAT 22

/* LG placeholder caps: "DUMMY=1" (S8, 8000 Hz, 1 ch) or, seen on a start in A3,
 * format S8 with 8 channels and no codec fields; lgaudiodec never outputs real S8 audio */
static gboolean
caps_are_dummy (GstCaps * caps)
{
  const GstStructure *s;
  const gchar *fmt;

  if (!caps || gst_caps_get_size (caps) < 1)
    return FALSE;
  s = gst_caps_get_structure (caps, 0);
  if (gst_structure_has_field (s, "DUMMY"))
    return TRUE;
  fmt = gst_structure_get_string (s, "format");
  return fmt && !strcmp (fmt, "S8") && !gst_structure_has_field (s, "es")
      && !gst_structure_has_field (s, "codec");
}

/* MAT ES 8ch/192k caps from lgaudiodec?  Returns rewritten caps (codec-str,
 * sample-number, au-length) if they need a rewrite, else NULL. */
static GstCaps *
eval_sink_caps (GstCaps * caps, gboolean * ok_out, const InjConfig * cfg, gchar ** why)
{
  const GstStructure *s;
  const gchar *cs;
  gboolean es = FALSE, need_name, need_au;
  gint dc = 0, dr = 0, sn = -1, al = -1;
  guint codec = 0;
  GstCaps *nc;
  GstStructure *ns;

  *ok_out = FALSE;
  if (!caps || gst_caps_get_size (caps) < 1)
    return NULL;
  s = gst_caps_get_structure (caps, 0);
  cs = gst_structure_get_string (s, "codec-str");
  gst_structure_get_boolean (s, "es", &es);
  gst_structure_get_int (s, "data-channels", &dc);
  gst_structure_get_int (s, "data-rate", &dr);
  gst_structure_get_int (s, "sample-number", &sn);
  gst_structure_get_int (s, "au-length", &al);
  gst_structure_get_uint (s, "codec", &codec);
  need_name = !cs || !*cs;
  *ok_out = es && dc == 8 && dr == 192000
      && ((cs && !strcmp (cs, "mat")) || (need_name && codec == LGADEC_CODEC_MAT));
  if (why)
    *why = *ok_out ? NULL : g_strdup_printf ("es=%d codec=%u codec-str=%s data-channels=%d "
        "data-rate=%d (needed: es=1, 8ch, 192000, codec-str=mat or codec=22)", es, codec,
        cs ? cs : "(none)", dc, dr);
  need_au = cfg->au_samples && cfg->au_length && (sn < 1 || al < 1);
  if (!*ok_out || cfg->mode == INJ_OFF || (!need_name && !need_au))
    return NULL;
  nc = gst_caps_copy (caps);
  ns = gst_caps_get_structure (nc, 0);
  if (need_name)
    gst_structure_set (ns, "codec-str", G_TYPE_STRING, "mat", NULL);
  if (need_au)
    gst_structure_set (ns, "sample-number", G_TYPE_INT, (gint) cfg->au_samples,
        "au-length", G_TYPE_INT, (gint) cfg->au_length, NULL);
  return nc;
}

static void
handle_caps (GstPadProbeInfo * info, GstEvent * ev)
{
  GstCaps *caps, *nc;
  const GstStructure *s;
  gboolean ok;
  gint sn = -1, al = -1;
  gboolean had_name;
  gchar *str, *why = NULL;
  InjConfig cfg;

  gst_event_parse_caps (ev, &caps);
  if (!caps || gst_caps_get_size (caps) < 1)
    return;
  if (caps_are_dummy (caps)) {
    /* placeholder caps (start, decoder re-init): pause injection, keep the queue - at the
     * start the real MAT caps follow within ~0.1 s, on a track change the real caps of the
     * new track clear it */
    g_mutex_lock (&inj.lock);
    inj.caps_ok = FALSE;
    g_free (inj.sink_caps_why);
    inj.sink_caps_why = g_strdup ("only placeholder caps (DUMMY)");
    if (inj.cfg.debug)
      ilog ("sink placeholder caps (DUMMY): injection paused, %u queued bursts kept", inj.q.length);
    g_mutex_unlock (&inj.lock);
    return;
  }
  s = gst_caps_get_structure (caps, 0);
  gst_structure_get_int (s, "sample-number", &sn);
  gst_structure_get_int (s, "au-length", &al);
  had_name = gst_structure_get_string (s, "codec-str")
      && *gst_structure_get_string (s, "codec-str");

  g_mutex_lock (&inj.lock);
  cfg = inj.cfg;
  g_mutex_unlock (&inj.lock);
  nc = eval_sink_caps (caps, &ok, &cfg, &why);

  g_mutex_lock (&inj.lock);
  g_free (inj.sink_caps_why);
  inj.sink_caps_why = why;
  if (!ok && inj.q.length) {
    ilog ("sink caps are not MAT any more: %u queued bursts dropped", inj.q.length);
    clear_queue_locked ();
    inj.discont = TRUE;
  }
  inj.caps_ok = ok;
  if (ok) {
    gboolean atmos = FALSE;
    gst_structure_get_boolean (s, "atmos", &atmos);
    inj.atmos = atmos;
  }
  if (inj.caps_resend) {
    gst_caps_unref (inj.caps_resend);   /* superseded by these caps */
    inj.caps_resend = NULL;
  }
  str = gst_caps_to_string (caps);
  ilog ("sink caps (%s): %s", ok ? "MAT ES 8ch/192k, injection allowed" :
      "not MAT ES 8ch/192k, no injection", str);
  g_free (str);
  g_mutex_unlock (&inj.lock);

  if (nc) {
    GstEvent *ne;

    ne = gst_event_new_caps (nc);
    gst_event_set_seqnum (ne, gst_event_get_seqnum (ev));
    gst_caps_unref (nc);
    gst_event_unref (ev);
    GST_PAD_PROBE_INFO_DATA (info) = ne;
    /* the old caps (and s) belong to ev, which is released above: only use copies */
    g_mutex_lock (&inj.lock);
    ilog ("caps rewritten: %ssample-number %d -> %d, au-length %d -> %d",
        had_name ? "" : "codec-str (missing) -> mat, ", sn,
        sn < 1 ? (gint) cfg.au_samples : sn, al, al < 1 ? (gint) cfg.au_length : al);
    g_mutex_unlock (&inj.lock);
  }
}

static void
inject_due (GstPad * pad)
{
  gint64 mono;
  guint n = 0;

  g_mutex_lock (&inj.lock);
  if (!inj.owner || inj.cfg.mode == INJ_OFF || inj.stopped || !inj.caps_ok
      || !inj.sink_seg_ok || inj.flow_err || !inj.sink) {
    g_mutex_unlock (&inj.lock);
    return;
  }
  mono = g_get_monotonic_time ();
  if (mono - inj.last_stop_check > 500000) {
    inj.last_stop_check = mono;
    if (access (INJ_STOP_FILE, F_OK) == 0 || (inj.cfg.disable_file
            && access (inj.cfg.disable_file, F_OK) == 0)) {
      inj.stopped = TRUE;
      ilog ("%s exists: injection stopped", access (INJ_STOP_FILE, F_OK) == 0 ?
          INJ_STOP_FILE : inj.cfg.disable_file);
      log_stats_locked ("stop-file");
      clear_queue_locked ();
      g_mutex_unlock (&inj.lock);
      return;
    }
  }
  if (inj.first_inject_mono && inj.cfg.max_seconds
      && mono - inj.first_inject_mono > (gint64) inj.cfg.max_seconds * G_USEC_PER_SEC) {
    inj.stopped = TRUE;
    ilog ("inject-max-seconds (%u s) reached: injection stopped", inj.cfg.max_seconds);
    log_stats_locked ("max-seconds");
    clear_queue_locked ();
    g_mutex_unlock (&inj.lock);
    return;
  }

  if (!earc_allows_locked (mono)) {
    /* no bypass to the eARC: drop what is due, keep the rest */
    GstClockTime now = sink_now_locked ();
    Burst *b;
    while (GST_CLOCK_TIME_IS_VALID (now) && (b = g_queue_peek_head (&inj.q))
        && b->rt <= now + (GstClockTime) inj.cfg.lead_ms * GST_MSECOND) {
      g_queue_pop_head (&inj.q);
      gst_buffer_unref (b->buf);
      g_free (b);
      inj.gated++;
      /* 5 s of playback without a way to the eARC: the TV mixes and decodes TrueHD itself
       * (TV speakers, for example), tell the app */
      if (++inj.gated_run == 250 && !inj.problem) {
        inj.problem = "decoded";
        ilog ("no injection for 5 s of playback: the sound output is mixed (TV speakers?), "
            "the TV decodes TrueHD itself, no passthrough");
        write_state_locked (FALSE);
      }
    }
    g_mutex_unlock (&inj.lock);
    return;
  }

  while (n < INJ_MAX_PER_CALL) {
    Burst *b = g_queue_peek_head (&inj.q);
    GstBuffer *buf;
    GstClockTime pts, dur, rt, now;
    GstClockTimeDiff lag;
    GstFlowReturn ret;
    gint64 t0, took, took_rt;
    GstClockTime rt0;

    if (!b)
      break;
    now = sink_now_locked ();
    if (!GST_CLOCK_TIME_IS_VALID (now))
      break;                    /* not PLAYING (yet) */
    if (b->rt + INJ_RUNAWAY_LATE < now) {
      GstClockTime late_rt = b->rt;
      g_queue_pop_head (&inj.q);
      gst_buffer_unref (b->buf);
      g_free (b);
      inj.dropped_runaway++;
      inj.discont = TRUE;
      if (inj.dropped_runaway == 1 || inj.dropped_runaway % 50 == 0)
        ilog ("burst more than 2 s late, dropped (rt %" GST_TIME_FORMAT ", now %"
            GST_TIME_FORMAT ", %" G_GUINT64_FORMAT " so far)", GST_TIME_ARGS (late_rt),
            GST_TIME_ARGS (now), inj.dropped_runaway);
      continue;
    }
    if (b->rt > now + (GstClockTime) inj.cfg.lead_ms * GST_MSECOND)
      break;                    /* not due yet */
    g_queue_pop_head (&inj.q);
    rt = b->rt;
    dur = b->dur;
    buf = b->buf;
    g_free (b);
    pts = gst_segment_position_from_running_time (&inj.sink_seg, GST_FORMAT_TIME, rt);
    if (!GST_CLOCK_TIME_IS_VALID (pts)) {
      gst_buffer_unref (buf);
      inj.dropped_noseg++;
      continue;
    }
    buf = gst_buffer_make_writable (buf);
    GST_BUFFER_PTS (buf) = pts;
    GST_BUFFER_DTS (buf) = GST_CLOCK_TIME_NONE;
    GST_BUFFER_DURATION (buf) = dur;
    GST_MINI_OBJECT_FLAG_SET (buf, LG_FLAG_ES);
    if (inj.discont) {
      GST_BUFFER_FLAG_SET (buf, GST_BUFFER_FLAG_DISCONT);
      inj.discont = FALSE;
    }
    lag = GST_CLOCK_DIFF (rt, now);
    inj.lag_min = MIN (inj.lag_min, lag);
    inj.lag_max = MAX (inj.lag_max, lag);
    rt0 = now;
    mono = g_get_monotonic_time ();
    if (inj.last_inject_mono)
      inj.gap_max_us = MAX (inj.gap_max_us, mono - inj.last_inject_mono);
    inj.last_inject_mono = mono;
    if (inj.injected == 0) {
      GstMapInfo m;
      gchar hex[3 * 16 + 1] = "";
      if (gst_buffer_map (buf, &m, GST_MAP_READ)) {
        guint i;
        for (i = 0; i < 16 && i < m.size; i++)
          g_snprintf (hex + 3 * i, 4, "%02x ", m.data[i]);
        gst_buffer_unmap (buf, &m);
      }
      ilog ("first injection: %" G_GSIZE_FORMAT " bytes, pts %" GST_TIME_FORMAT
          " (rt %" GST_TIME_FORMAT ", now %" GST_TIME_FORMAT "), queue %u, first bytes %s",
          gst_buffer_get_size (buf), GST_TIME_ARGS (pts), GST_TIME_ARGS (rt),
          GST_TIME_ARGS (now), inj.q.length, hex);
      inj.first_inject_mono = mono;
      g_free (inj.first_inject_utc);
      inj.first_inject_utc = inj_utc_timestamp ();
    }
    g_mutex_unlock (&inj.lock);

    g_private_set (&inj_busy, GINT_TO_POINTER (1));
    t0 = g_get_monotonic_time ();
    ret = gst_pad_chain (pad, buf);
    took = g_get_monotonic_time () - t0;
    g_private_set (&inj_busy, NULL);

    g_mutex_lock (&inj.lock);
    if (!inj.owner)
      break;
    inj.chain_max_us = MAX (inj.chain_max_us, took);
    /* A sink in PAUSED (pause, buffering after a seek) holds the burst until PLAYING: that is
     * no hang. The running time stands still meanwhile, so only count what it advanced. */
    now = sink_now_locked ();
    took_rt = GST_CLOCK_TIME_IS_VALID (now) && now > rt0 ?
        (gint64) ((now - rt0) / GST_USECOND) : 0;
    took_rt = MIN (took_rt, took);
    if (inj.cfg.watchdog_ms && took > (gint64) inj.cfg.watchdog_ms * 1000
        && took_rt <= (gint64) inj.cfg.watchdog_ms * 1000) {
      inj.paused_handovers++;
      if (inj.paused_handovers <= 5 || inj.cfg.debug)
        ilog ("handing a burst to the sink took %.0f ms, but playback was paused (%.0f ms of "
            "running time): injection continues", took / 1000.0, took_rt / 1000.0);
    }
    if (inj.cfg.watchdog_ms && took_rt > (gint64) inj.cfg.watchdog_ms * 1000) {
      inj.watchdog_hits++;
      inj.stopped = TRUE;
      ilog ("watchdog: handing a burst to the sink took %.0f ms (limit %u ms), injection "
          "stopped for this playback", took_rt / 1000.0, inj.cfg.watchdog_ms);
      log_stats_locked ("watchdog");
      inj.problem = "watchdog";
      write_state_locked (FALSE);
      clear_queue_locked ();
      break;
    }
    if (ret != GST_FLOW_OK) {
      /* FLUSHING/EOS are normal when stopping or seeking: pause until the next segment */
      inj.flow_err = TRUE;
      if (ret != GST_FLOW_FLUSHING && ret != GST_FLOW_EOS) {
        inj.chain_errors++;
        ilog ("sink returned %s, injection paused until the next segment",
            gst_flow_get_name (ret));
      } else if (inj.cfg.debug)
        ilog ("sink returned %s (stop/seek), injection paused until the next segment",
            gst_flow_get_name (ret));
      break;
    }
    inj.injected++;
    n++;
    inj.gated_run = 0;
    if (inj.problem && !g_strcmp0 (inj.problem, "decoded")) {
      inj.problem = NULL;
      ilog ("the eARC output passes sound unmixed again, passthrough goes on");
      write_state_locked (FALSE);
    }
    if (inj.injected == 1 || g_get_monotonic_time () - inj.last_state_mono >= G_USEC_PER_SEC)
      write_state_locked (FALSE);
    if (g_get_monotonic_time () - inj.last_stats_mono >=
        (gint64) inj.cfg.stats_seconds * G_USEC_PER_SEC)
      log_stats_locked ("periodic");
  }
  if (n >= 3)
    inj.catchup_calls++;
  g_mutex_unlock (&inj.lock);
}

/* For MAT the DSP stamps its PCM/metadata always with 0. From the start of the file that is only
 * "late" and gets rendered at once; the renderer's back-pressure then paces the DSP decoder.
 * After a seek, 0 lies before the segment and basesink drops everything: nothing paces the
 * decoder any more, it empties the player's audio queue and the player rebuffers several
 * times per second. Lift such timestamps to the segment start = same behaviour as at 0. */
static void
clip_pcm_pts (GstPadProbeInfo * info)
{
  GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER (info);
  GstClockTime start;

  g_mutex_lock (&inj.lock);
  if (!inj.owner || inj.cfg.mode == INJ_OFF || !inj.cfg.pcm_clip || !inj.caps_ok
      || !inj.sink_seg_ok || inj.sink_seg.rate <= 0 || !GST_BUFFER_PTS_IS_VALID (buf)
      || GST_MINI_OBJECT_FLAG_IS_SET (buf, LG_FLAG_ES)
      || GST_BUFFER_PTS (buf) >= inj.sink_seg.start) {
    g_mutex_unlock (&inj.lock);
    return;
  }
  start = inj.sink_seg.start;
  inj.pcm_clipped++;
  if (!inj.pcm_clip_logged) {
    inj.pcm_clip_logged = TRUE;
    ilog ("PCM timestamps before the segment (%" GST_TIME_FORMAT " < %" GST_TIME_FORMAT
        ", after a seek) are lifted to the segment start",
        GST_TIME_ARGS (GST_BUFFER_PTS (buf)), GST_TIME_ARGS (start));
  }
  g_mutex_unlock (&inj.lock);
  buf = gst_buffer_make_writable (buf);
  GST_BUFFER_PTS (buf) = start;
  GST_PAD_PROBE_INFO_DATA (info) = buf;
}

static GstPadProbeReturn
sink_probe (GstPad * pad, GstPadProbeInfo * info, gpointer u)
{
  if (g_private_get (&inj_busy))
    return GST_PAD_PROBE_OK;    /* our own buffer passing through */

  if (info->type & (GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM | GST_PAD_PROBE_TYPE_EVENT_FLUSH)) {
    GstEvent *ev = GST_PAD_PROBE_INFO_EVENT (info);
    switch (GST_EVENT_TYPE (ev)) {
      case GST_EVENT_CAPS:
        handle_caps (info, ev);
        break;
      case GST_EVENT_SEGMENT:
        g_mutex_lock (&inj.lock);
        gst_event_copy_segment (ev, &inj.sink_seg);
        inj.sink_seg_ok = (inj.sink_seg.format == GST_FORMAT_TIME);
        inj.pcm_clip_logged = FALSE;
        inj.flow_err = FALSE;
        g_mutex_unlock (&inj.lock);
        break;
      case GST_EVENT_FLUSH_STOP:
        g_mutex_lock (&inj.lock);
        inj.sink_seg_ok = FALSE;
        inj.flow_err = FALSE;
        inj.discont = TRUE;
        g_mutex_unlock (&inj.lock);
        break;
      default:
        break;
    }
    return GST_PAD_PROBE_OK;
  }
  if (info->type & GST_PAD_PROBE_TYPE_BUFFER) {
    GstCaps *nc;
    g_mutex_lock (&inj.lock);
    nc = inj.caps_resend;
    inj.caps_resend = NULL;
    g_mutex_unlock (&inj.lock);
    if (nc) {
      /* streaming thread: the sink handles these like caps from upstream */
      gst_pad_send_event (pad, gst_event_new_caps (nc));
      gst_caps_unref (nc);
    }
    clip_pcm_pts (info);
    inject_due (pad);
  }
  return GST_PAD_PROBE_OK;
}

/* ------------------------------------------------------------------------- */
/* lifecycle (called by the packer)                                           */

void
inj_start (GstElement * packer, const InjConfig * cfg, const gchar * log_file,
    gint instance)
{
  GstObject *o, *p;
  GList *found, *l;

  g_mutex_lock (&inj.lock);
  if (inj.owner) {
    g_mutex_unlock (&inj.lock);
    GST_WARNING_OBJECT (packer, "injector already owned by another packer");
    return;
  }
  inj.owner = packer;
  inj.cfg = *cfg;
  g_free (inj.log_file);
  inj.log_file = g_strdup (log_file);
  g_free (inj.state_file);
  inj.state_file = NULL;
  if (log_file && *log_file && g_strcmp0 (log_file, "none"))
    inj.state_file = g_str_has_suffix (log_file, ".log") ?
        g_strdup_printf ("%.*s.state", (int) strlen (log_file) - 4, log_file) :
        g_strdup_printf ("%s.state", log_file);
  inj.instance = instance;
  inj.atmos = FALSE;
  inj.problem = NULL;
  inj.gated_run = 0;
  inj.last_state_mono = 0;
  g_free (inj.first_inject_utc);
  inj.first_inject_utc = NULL;
  inj.captured = inj.injected = inj.dropped_runaway = inj.dropped_overflow = 0;
  inj.dropped_noseg = inj.dropped_size = inj.chain_errors = 0;
  inj.gated = inj.watchdog_hits = inj.paused_handovers = inj.pcm_clipped = 0;
  inj.pcm_clip_logged = FALSE;
  inj.first_capture_mono = 0;
  inj.nocaps_warned = FALSE;
  g_free (inj.sink_caps_why);
  inj.sink_caps_why = NULL;
  inj.earc_state = 0;
  inj.earc_last_mono = 0;
  inj.last_stats_mono = g_get_monotonic_time ();
  if (!inj.cfg.stats_seconds)
    inj.cfg.stats_seconds = 60;
  inj.caps_ok = inj.stopped = inj.flow_err = FALSE;
  inj.sink_seg_ok = FALSE;
  inj.discont = TRUE;
  inj.first_inject_mono = inj.last_stop_check = inj.last_inject_mono = 0;
  inj.n_dec = 0;
  clear_queue_locked ();
  reset_diag_locked ();
  if (cfg->mode != INJ_OFF && access (INJ_STOP_FILE, F_OK) == 0) {
    inj.stopped = TRUE;
    ilog ("%s exists: injection disabled for this run", INJ_STOP_FILE);
  }
  if (cfg->mode != INJ_OFF && cfg->disable_file && access (cfg->disable_file, F_OK) == 0) {
    inj.stopped = TRUE;
    ilog ("%s exists: injection disabled", cfg->disable_file);
  }
  ilog ("start (rev 3.6): mode=%s au=%u/%u lead=%u ms max=%u s watchdog=%u ms earc-check=%s "
      "stats=%u s log=%s; frames from lgaudiodec input, IEC 61937-9 big-endian",
      inj_mode_name (cfg->mode), cfg->au_samples, cfg->au_length, cfg->lead_ms,
      cfg->max_seconds, cfg->watchdog_ms, inj_earc_check_name (cfg->earc_check),
      inj.cfg.stats_seconds, cfg->debug ? "debug" : "normal");
  g_mutex_unlock (&inj.lock);

  /* top-level bin (playbin3 on the TV) */
  o = gst_object_ref (GST_OBJECT (packer));
  while ((p = gst_object_get_parent (o))) {
    gst_object_unref (o);
    o = p;
  }
  if (!GST_IS_BIN (o)) {
    g_mutex_lock (&inj.lock);
    ilog ("packer is not inside a bin, nothing to attach to");
    g_mutex_unlock (&inj.lock);
    gst_object_unref (o);
    return;
  }

  g_mutex_lock (&inj.lock);
  inj.top = GST_BIN (o);        /* keeps the reference */
  inj.added_id = g_signal_connect (inj.top, "deep-element-added",
      G_CALLBACK (on_deep_element_added), NULL);
  ilog ("watching %s for the audio decoder and sink", GST_ELEMENT_NAME (inj.top));
  g_mutex_unlock (&inj.lock);

  found = find_existing (GST_BIN (o));
  g_mutex_lock (&inj.lock);
  for (l = found; l; l = l->next)
    consider_element_locked (l->data);
  g_mutex_unlock (&inj.lock);
  g_list_free_full (found, gst_object_unref);
}

void
inj_stop (GstElement * packer)
{
  GstPad *pad = NULL;
  GstElement *sink = NULL;
  GstBin *top = NULL;
  gulong probe_id = 0, added_id = 0;
  DecWatch dec[MAX_DECODERS];
  guint n_dec, i;

  g_mutex_lock (&inj.lock);
  if (inj.owner != packer) {
    g_mutex_unlock (&inj.lock);
    return;
  }
  log_stats_locked ("stop");
  write_state_locked (TRUE);
  inj.owner = NULL;
  pad = inj.pad;
  sink = inj.sink;
  top = inj.top;
  probe_id = inj.probe_id;
  added_id = inj.added_id;
  n_dec = inj.n_dec;
  memcpy (dec, inj.dec, sizeof (dec));
  inj.pad = NULL;
  inj.sink = NULL;
  inj.top = NULL;
  inj.probe_id = inj.added_id = 0;
  inj.n_dec = 0;
  if (inj.caps_resend) {
    gst_caps_unref (inj.caps_resend);
    inj.caps_resend = NULL;
  }
  clear_queue_locked ();
  g_mutex_unlock (&inj.lock);

  for (i = 0; i < n_dec; i++) {
    if (dec[i].pad) {
      gst_pad_remove_probe (dec[i].pad, dec[i].probe_id);
      gst_object_unref (dec[i].pad);
    }
    if (dec[i].e)
      gst_object_unref (dec[i].e);
  }
  if (pad) {
    if (probe_id)
      gst_pad_remove_probe (pad, probe_id);
    gst_object_unref (pad);
  }
  if (sink)
    gst_object_unref (sink);
  if (top) {
    if (added_id)
      g_signal_handler_disconnect (top, added_id);
    gst_object_unref (top);
  }
}
