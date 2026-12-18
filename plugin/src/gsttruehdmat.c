/*
 * truehdmatpack - GStreamer element that packs Dolby TrueHD access units into
 * MAT frames (IEC 61937-9 layout), optionally with IEC 61937 burst preamble.
 *
 * Plugin "truehdmat" of TrueHD Passthrough, TrueHD over eARC on LG webOS.
 * The packing itself lives in matpack.c (port of FFmpeg's spdifenc TrueHD code).
 *
 * Defaults of all properties are read from truehdmat.conf next to the plugin
 * file every time an element is created (or from $TRUEHDMAT_CONF), because the
 * element is autoplugged by parsebin and its properties cannot be set from
 * outside.  A short status log is appended to /tmp/truehdmat.log (configurable).
 *
 * Optionally (inject=zero|mat in truehdmat.conf) inject.c takes the MAT frames at
 * the input of LG's audio decoder and feeds them as IEC 61937 "ES" buffers into
 * LG's audiosink; the element only starts and stops it.
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License as published by
 * the Free Software Foundation; either version 2.1 of the License, or (at
 * your option) any later version.
 */
#include <gst/gst.h>

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "matpack.h"
#include "inject.h"

#define PACKAGE           "truehdmat"
#define PLUGIN_VERSION    "1.24.10"
#define TRUEHDMAT_REV     "1.0.0"
#define DEFAULT_LOG       "/tmp/truehdmat.log"
/* Caps name of the packed output. starfish derives the codec name reported to
 * audiooutputd from the decoder input caps ("audio/x-" stripped): audio/x-truehd
 * becomes "truehd", which libumi knows; audio/x-true-hd becomes "true-hd" (unknown). */
#define OUT_NAME_TRUEHD   "audio/x-truehd"
#define OUT_NAME_TRUE_HD  "audio/x-true-hd"
#define DEFAULT_OUT_NAME  OUT_NAME_TRUEHD
#define LOG_MAX_SIZE      (256 * 1024)
#define DISABLE_FILE      "inject.disabled"   /* next to the plugin: never inject */

GST_DEBUG_CATEGORY_STATIC (truehdmat_debug);
#define GST_CAT_DEFAULT truehdmat_debug

#define GST_TYPE_TRUEHD_MAT (gst_truehd_mat_get_type ())
G_DECLARE_FINAL_TYPE (GstTrueHDMat, gst_truehd_mat, GST, TRUEHD_MAT, GstElement)

struct _GstTrueHDMat
{
  GstElement parent;

  GstPad *sinkpad;
  GstPad *srcpad;

  /* settings (defaults from truehdmat.conf) */
  gboolean iec61937;
  gboolean byte_swap;
  gboolean passthrough;
  guint max_buffer_size;
  gchar *log_file;
  gchar *output_name;           /* OUT_NAME_TRUEHD or OUT_NAME_TRUE_HD */
  InjConfig inj;                /* ES injection into LG's audiosink (inject.c) */
  gchar *conf_used;             /* path of the config actually read, or NULL */
  gchar *conf_status;           /* human readable result of reading the config */

  /* state */
  MatPacker *pk;
  GByteArray *pending;          /* incomplete access unit carried over between buffers */
  gint64 pending_ts;            /* timestamp of the AU starting at pending[0] */
  gboolean discont;
  gboolean caps_sent;
  gint instance;

  /* statistics for the log */
  guint64 in_buffers;
  guint64 out_frames;
  guint64 out_buffers;
  guint64 resets;
  guint64 errors;
  guint64 not_linked;           /* frames pushed while the track is not selected */
  gboolean unlinked;            /* last push returned not-linked */
  guint64 invalid_logged;
  gboolean first_frame_logged;
  gboolean first_in_logged;
  gboolean debug;               /* log-level=debug */
  guint stats_seconds;          /* interval of the statistics lines */
};

enum
{
  PROP_0,
  PROP_IEC61937,
  PROP_BYTE_SWAP,
  PROP_PASSTHROUGH,
  PROP_MAX_BUFFER_SIZE,
  PROP_LOG_FILE,
  PROP_OUTPUT_NAME,
  PROP_CONFIG_FILE,
};

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE ("sink",
    GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS ("audio/x-true-hd"));

static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE ("src",
    GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS ("audio/x-truehd, framed = (boolean) true, "
        "alignment = (string) { mat, au }; "
        "audio/x-true-hd, framed = (boolean) true, "
        "alignment = (string) { mat, au }"));

G_DEFINE_TYPE (GstTrueHDMat, gst_truehd_mat, GST_TYPE_ELEMENT);

static gchar *plugin_conf_path = NULL;  /* <plugin dir>/truehdmat.conf */
static gchar *plugin_disable_path = NULL;       /* <plugin dir>/inject.disabled */
static gint instance_counter = 0;

/* ------------------------------------------------------------------------- */
/* status log                                                                 */

static void
tlog (GstTrueHDMat * self, const gchar * fmt, ...)
{
  va_list ap;
  gchar *msg;
  FILE *f;
  gchar *ts;

  va_start (ap, fmt);
  msg = g_strdup_vprintf (fmt, ap);
  va_end (ap);

  GST_INFO_OBJECT (self, "%s", msg);

  if (self->log_file && *self->log_file && g_strcmp0 (self->log_file, "none")) {
    f = fopen (self->log_file, "a");
    if (f) {
      ts = inj_utc_timestamp ();     /* UTC, like the kernel log */
      fprintf (f, "%s [pid %d #%d] %s\n", ts, (int) getpid (), self->instance, msg);
      fclose (f);
      g_free (ts);
    }
  }
  g_free (msg);
}

static void
log_stats (GstTrueHDMat * self, const gchar * why)
{
  MatPacker *p = self->pk;
  tlog (self, "stats (%s): in_buffers=%" G_GUINT64_FORMAT " au_packed=%"
      G_GUINT64_FORMAT " au_no_sync=%" G_GUINT64_FORMAT " au_invalid=%"
      G_GUINT64_FORMAT " timing_anomalies=%" G_GUINT64_FORMAT
      " mat_frames=%" G_GUINT64_FORMAT " out_buffers=%" G_GUINT64_FORMAT
      " resets=%" G_GUINT64_FORMAT " errors=%" G_GUINT64_FORMAT
      " not_linked=%" G_GUINT64_FORMAT " rate=%d", why, self->in_buffers, p->au_in,
      p->au_dropped_no_sync, p->au_invalid, p->timing_anomalies, self->out_frames,
      self->out_buffers, self->resets, self->errors, self->not_linked, p->rate);
}

/* ------------------------------------------------------------------------- */
/* config file: key=value per line, '#' comments                              */

static gboolean
parse_bool (const gchar * v, gboolean * out)
{
  if (!g_ascii_strcasecmp (v, "1") || !g_ascii_strcasecmp (v, "true")
      || !g_ascii_strcasecmp (v, "yes") || !g_ascii_strcasecmp (v, "on")) {
    *out = TRUE;
    return TRUE;
  }
  if (!g_ascii_strcasecmp (v, "0") || !g_ascii_strcasecmp (v, "false")
      || !g_ascii_strcasecmp (v, "no") || !g_ascii_strcasecmp (v, "off")) {
    *out = FALSE;
    return TRUE;
  }
  return FALSE;
}

static void
read_config (GstTrueHDMat * self)
{
  const gchar *path = g_getenv ("TRUEHDMAT_CONF");
  gchar *contents = NULL;
  gchar **lines, **l;
  GString *status = g_string_new (NULL);
  GError *err = NULL;

  if (!path || !*path)
    path = plugin_conf_path;

  g_free (self->conf_used);
  self->conf_used = NULL;
  if (!path) {
    g_string_append (status, "no config path known, using built-in defaults");
  } else if (!g_file_get_contents (path, &contents, NULL, &err)) {
    g_string_append_printf (status, "config %s not readable (%s), using defaults",
        path, err ? err->message : "?");
    g_clear_error (&err);
  } else {
    self->conf_used = g_strdup (path);
    g_string_append_printf (status, "config %s read", path);
    lines = g_strsplit (contents, "\n", -1);
    for (l = lines; *l; l++) {
      gchar *line = g_strstrip (*l);
      gchar *eq, *key, *val;
      gboolean b;

      if (!*line || line[0] == '#')
        continue;
      eq = strchr (line, '=');
      if (!eq) {
        g_string_append_printf (status, "; ignored line '%s'", line);
        continue;
      }
      *eq = '\0';
      key = g_strstrip (line);
      val = g_strstrip (eq + 1);
      if (!g_ascii_strcasecmp (key, "iec61937") && parse_bool (val, &b))
        self->iec61937 = b;
      else if (!g_ascii_strcasecmp (key, "byte-swap") && parse_bool (val, &b))
        self->byte_swap = b;
      else if (!g_ascii_strcasecmp (key, "passthrough") && parse_bool (val, &b))
        self->passthrough = b;
      else if (!g_ascii_strcasecmp (key, "max-buffer-size"))
        self->max_buffer_size = (guint) g_ascii_strtoull (val, NULL, 10);
      else if (!g_ascii_strcasecmp (key, "log")) {
        g_free (self->log_file);
        self->log_file = g_strdup (val);
      } else if (!g_ascii_strcasecmp (key, "inject")) {
        if (!inj_parse_mode (val, &self->inj.mode))
          g_string_append_printf (status, "; invalid inject=%s (off|zero|mat), using off", val);
      } else if (!g_ascii_strcasecmp (key, "inject-au")) {
        gchar *end = NULL;
        guint64 sn = g_ascii_strtoull (val, &end, 10), al = 0;
        if (end && *end == '/')
          al = g_ascii_strtoull (end + 1, &end, 10);
        if (!g_ascii_strcasecmp (val, "0") || !g_ascii_strcasecmp (val, "off")) {
          self->inj.au_samples = self->inj.au_length = 0;
        } else if (end && !*end && sn > 0 && al > 0 && sn <= 8192 && al <= sn) {
          self->inj.au_samples = (guint) sn;
          self->inj.au_length = (guint) al;
        } else
          g_string_append_printf (status, "; invalid inject-au=%s (e.g. 960/240 or 0)", val);
      } else if (!g_ascii_strcasecmp (key, "inject-lead-ms")) {
        guint64 v = g_ascii_strtoull (val, NULL, 10);
        if (v >= 1 && v <= 1000)
          self->inj.lead_ms = (guint) v;
        else
          g_string_append_printf (status, "; invalid inject-lead-ms=%s (1..1000)", val);
      } else if (!g_ascii_strcasecmp (key, "inject-max-seconds")) {
        self->inj.max_seconds = (guint) g_ascii_strtoull (val, NULL, 10);
      } else if (!g_ascii_strcasecmp (key, "inject-watchdog-ms")) {
        guint64 v = g_ascii_strtoull (val, NULL, 10);
        if (v == 0 || (v >= 100 && v <= 10000))
          self->inj.watchdog_ms = (guint) v;
        else
          g_string_append_printf (status, "; invalid inject-watchdog-ms=%s (0 or 100..10000)", val);
      } else if (!g_ascii_strcasecmp (key, "inject-pcm-clip")) {
        if (!g_ascii_strcasecmp (val, "on") || !g_ascii_strcasecmp (val, "off"))
          self->inj.pcm_clip = !g_ascii_strcasecmp (val, "on");
        else
          g_string_append_printf (status, "; invalid inject-pcm-clip=%s (on|off)", val);
      } else if (!g_ascii_strcasecmp (key, "inject-earc-check")) {
        if (!inj_parse_earc_check (val, &self->inj.earc_check))
          g_string_append_printf (status, "; invalid inject-earc-check=%s (auto|yes|no)", val);
      } else if (!g_ascii_strcasecmp (key, "inject-stats-seconds")) {
        guint64 v = g_ascii_strtoull (val, NULL, 10);
        if (v >= 5 && v <= 3600)
          self->stats_seconds = (guint) v;
        else
          g_string_append_printf (status, "; invalid inject-stats-seconds=%s (5..3600)", val);
      } else if (!g_ascii_strcasecmp (key, "log-level")) {
        if (!g_ascii_strcasecmp (val, "debug"))
          self->debug = TRUE;
        else if (!g_ascii_strcasecmp (val, "normal"))
          self->debug = FALSE;
        else
          g_string_append_printf (status, "; invalid log-level=%s (normal|debug)", val);
      } else if (!g_ascii_strcasecmp (key, "output-name")
          && (!strcmp (val, OUT_NAME_TRUEHD) || !strcmp (val, OUT_NAME_TRUE_HD))) {
        g_free (self->output_name);
        self->output_name = g_strdup (val);
      } else
        g_string_append_printf (status, "; ignored '%s=%s'", key, val);
    }
    g_strfreev (lines);
    g_free (contents);
  }
  g_free (self->conf_status);
  self->conf_status = g_string_free (status, FALSE);
}

static void
maybe_truncate_log (const gchar * path)
{
  FILE *f;
  long size = 0;

  if (!path || !*path || !g_strcmp0 (path, "none"))
    return;
  f = fopen (path, "r");
  if (!f)
    return;
  if (fseek (f, 0, SEEK_END) == 0)
    size = ftell (f);
  fclose (f);
  if (size > LOG_MAX_SIZE) {
    f = fopen (path, "w");
    if (f) {
      fprintf (f, "(log truncated, exceeded %d bytes)\n", LOG_MAX_SIZE);
      fclose (f);
    }
  }
}

/* ------------------------------------------------------------------------- */

static void
reset_state (GstTrueHDMat * self, const gchar * why, gboolean count)
{
  matpack_reset (self->pk);
  g_byte_array_set_size (self->pending, 0);
  self->pending_ts = MATPACK_TS_NONE;
  self->discont = TRUE;
  if (count) {
    self->resets++;
    tlog (self, "reset (%s), partial MAT frame dropped", why);
  }
}

static gchar *
hexdump (const guint8 * d, gsize n)
{
  GString *s = g_string_new (NULL);
  gsize i;
  for (i = 0; i < n; i++)
    g_string_append_printf (s, "%s%02x", i ? " " : "", d[i]);
  return g_string_free (s, FALSE);
}

static GstCaps *
make_src_caps (GstTrueHDMat * self, GstCaps * in)
{
  GstCaps *out = gst_caps_copy (in);
  guint i;

  for (i = 0; i < gst_caps_get_size (out); i++) {
    GstStructure *s = gst_caps_get_structure (out, i);
    if (!self->passthrough)
      gst_structure_set_name (s, self->output_name);
    gst_structure_set (s, "framed", G_TYPE_BOOLEAN, TRUE,
        "alignment", G_TYPE_STRING, self->passthrough ? "au" : "mat", NULL);
    if (!self->passthrough)
      gst_structure_set (s,
          "mat-packing", G_TYPE_STRING, self->iec61937 ? "iec61937" : "mat",
          "mat-byte-order", G_TYPE_STRING, self->byte_swap ? "le" : "be", NULL);
  }
  return out;
}

static GstFlowReturn
push_frame (GstTrueHDMat * self, const MatFrame * fr)
{
  gsize size = matpack_output_size (self->iec61937);
  guint8 *tmp = g_malloc (size);
  gsize off = 0, chunk;
  GstFlowReturn ret = GST_FLOW_OK;
  gboolean first = TRUE;

  matpack_format (fr->frame, tmp, self->iec61937, self->byte_swap);
  self->out_frames++;

  if (!self->first_frame_logged) {
    gchar *hex = hexdump (tmp, 32);
    tlog (self, "first output frame: %" G_GSIZE_FORMAT " bytes, pts=%"
        GST_TIME_FORMAT " dur=%" GST_TIME_FORMAT ", first 32 bytes: %s",
        size, GST_TIME_ARGS (fr->pts < 0 ? GST_CLOCK_TIME_NONE : (GstClockTime)
            fr->pts), GST_TIME_ARGS ((GstClockTime) fr->duration), hex);
    g_free (hex);
    self->first_frame_logged = TRUE;
  }

  chunk = (self->max_buffer_size && self->max_buffer_size < size) ?
      self->max_buffer_size : size;

  while (off < size && ret == GST_FLOW_OK) {
    gsize n = MIN (chunk, size - off);
    GstBuffer *buf = gst_buffer_new_allocate (NULL, n, NULL);

    gst_buffer_fill (buf, 0, tmp + off, n);
    if (first) {
      GST_BUFFER_PTS (buf) = fr->pts < 0 ? GST_CLOCK_TIME_NONE :
          (GstClockTime) fr->pts;
      GST_BUFFER_DTS (buf) = GST_BUFFER_PTS (buf);
      GST_BUFFER_DURATION (buf) = (GstClockTime) fr->duration;
      if (self->discont) {
        GST_BUFFER_FLAG_SET (buf, GST_BUFFER_FLAG_DISCONT);
        self->discont = FALSE;
      }
      first = FALSE;
    }
    off += n;
    self->out_buffers++;
    ret = gst_pad_push (self->srcpad, buf);
  }
  g_free (tmp);

  if (ret == GST_FLOW_NOT_LINKED) {
    /* TrueHD track exists but is not selected: not an error. Packing goes on (a few
     * MB/s of copying) so that a switch to this track starts with aligned MAT frames. */
    self->not_linked++;
    if (!self->unlinked)
      tlog (self, "output not linked (TrueHD track not selected), packing continues");
    self->unlinked = TRUE;
  } else if (ret != GST_FLOW_OK && ret != GST_FLOW_FLUSHING) {
    self->errors++;
    if (self->errors <= 5)
      tlog (self, "push returned %s", gst_flow_get_name (ret));
  } else if (ret == GST_FLOW_OK && self->unlinked) {
    self->unlinked = FALSE;
    tlog (self, "output linked (TrueHD track selected) after %" G_GUINT64_FORMAT
        " unlinked frames", self->not_linked);
  }
  if (self->out_frames % ((guint64) self->stats_seconds * 50) == 0)
    log_stats (self, "periodic");
  return ret;
}

/* feed one complete access unit into the packer */
static GstFlowReturn
handle_au (GstTrueHDMat * self, const guint8 * au, gsize len, gint64 ts)
{
  MatFrame fr;
  int r = matpack_push_au (self->pk, au, len, ts, &fr);

  if (r == 1)
    return push_frame (self, &fr);
  /* r < 0: either before the first major sync (normal at start, counted in
   * au_no_sync) or an invalid AU (counted as error) */
  if (r < 0 && self->pk->au_invalid > self->invalid_logged) {
    self->invalid_logged = self->pk->au_invalid;
    self->errors++;
    if (self->invalid_logged <= 5)
      tlog (self, "invalid access unit (len %" G_GSIZE_FORMAT ") dropped", len);
  }
  return GST_FLOW_OK;
}

static GstFlowReturn
gst_truehd_mat_chain (GstPad * pad, GstObject * parent, GstBuffer * buf)
{
  GstTrueHDMat *self = GST_TRUEHD_MAT (parent);
  GstMapInfo map;
  GstFlowReturn ret = GST_FLOW_OK;
  GstClockTime bts;
  gint64 ts;
  const guint8 *d;
  gsize avail;

  if (self->passthrough)
    return gst_pad_push (self->srcpad, buf);

  if (GST_BUFFER_IS_DISCONT (buf) && self->in_buffers > 0)
    reset_state (self, "DISCONT buffer", TRUE);
  self->in_buffers++;

  bts = GST_BUFFER_PTS_IS_VALID (buf) ? GST_BUFFER_PTS (buf) : GST_BUFFER_DTS (buf);
  ts = GST_CLOCK_TIME_IS_VALID (bts) ? (gint64) bts : MATPACK_TS_NONE;

  if (!gst_buffer_map (buf, &map, GST_MAP_READ)) {
    gst_buffer_unref (buf);
    self->errors++;
    tlog (self, "cannot map input buffer");
    return GST_FLOW_ERROR;
  }

  if (!self->first_in_logged) {
    gchar *hex = hexdump (map.data, MIN (map.size, 16));
    tlog (self, "first input buffer: %" G_GSIZE_FORMAT " bytes, pts=%"
        GST_TIME_FORMAT ", first bytes: %s", map.size, GST_TIME_ARGS (bts), hex);
    g_free (hex);
    self->first_in_logged = TRUE;
  }

  d = map.data;
  avail = map.size;

  /* complete an AU carried over from the previous buffer */
  if (self->pending->len) {
    gsize need;
    if (self->pending->len < 2) {
      gsize take = MIN (2 - self->pending->len, avail);
      g_byte_array_append (self->pending, d, take);
      d += take;
      avail -= take;
    }
    need = matpack_au_length (self->pending->data, self->pending->len);
    if (self->pending->len >= 2 && need == 0) {
      self->errors++;
      tlog (self, "invalid AU header in carried-over data, dropping %u bytes",
          self->pending->len);
      g_byte_array_set_size (self->pending, 0);
    } else if (need) {
      gsize take = MIN (need - self->pending->len, avail);
      g_byte_array_append (self->pending, d, take);
      d += take;
      avail -= take;
      if (self->pending->len == need) {
        ret = handle_au (self, self->pending->data, need, self->pending_ts);
        g_byte_array_set_size (self->pending, 0);
        self->pending_ts = MATPACK_TS_NONE;
      }
    }
    /* the buffer timestamp belongs to the first AU starting in this buffer */
  }

  while (avail >= 2 && ret == GST_FLOW_OK) {
    gsize len = matpack_au_length (d, avail);
    if (!len) {
      self->errors++;
      if (self->errors <= 5)
        tlog (self, "invalid AU header, dropping %" G_GSIZE_FORMAT
            " bytes of this buffer", avail);
      avail = 0;
      break;
    }
    if (len > avail)
      break;
    ret = handle_au (self, d, len, ts);
    ts = MATPACK_TS_NONE;       /* following AUs are extrapolated via input_timing */
    d += len;
    avail -= len;
  }
  if (avail && ret == GST_FLOW_OK) {
    g_byte_array_append (self->pending, d, avail);
    self->pending_ts = ts;
  }

  gst_buffer_unmap (buf, &map);
  gst_buffer_unref (buf);
  return ret;
}

static gboolean
gst_truehd_mat_sink_event (GstPad * pad, GstObject * parent, GstEvent * event)
{
  GstTrueHDMat *self = GST_TRUEHD_MAT (parent);

  switch (GST_EVENT_TYPE (event)) {
    case GST_EVENT_CAPS:{
      GstCaps *in, *out;
      gchar *s_in, *s_out;
      gboolean ok;

      gst_event_parse_caps (event, &in);
      out = make_src_caps (self, in);
      s_in = gst_caps_to_string (in);
      s_out = gst_caps_to_string (out);
      tlog (self, "caps in : %s", s_in);
      tlog (self, "caps out: %s", s_out);
      g_free (s_in);
      g_free (s_out);
      gst_event_unref (event);
      ok = gst_pad_push_event (self->srcpad, gst_event_new_caps (out));
      gst_caps_unref (out);
      self->caps_sent = TRUE;
      return ok;
    }
    case GST_EVENT_FLUSH_STOP:
      reset_state (self, "flush", TRUE);
      break;
    case GST_EVENT_SEGMENT:
      if (self->in_buffers > 0 && self->pending->len)
        reset_state (self, "new segment", TRUE);
      break;
    case GST_EVENT_EOS:
      log_stats (self, "EOS");
      break;
    default:
      break;
  }
  return gst_pad_event_default (pad, parent, event);
}

static GstStateChangeReturn
gst_truehd_mat_change_state (GstElement * element, GstStateChange transition)
{
  GstTrueHDMat *self = GST_TRUEHD_MAT (element);
  GstStateChangeReturn ret;

  if (transition == GST_STATE_CHANGE_READY_TO_PAUSED) {
    reset_state (self, "start", FALSE);
    if (!self->passthrough)
      inj_start (element, &self->inj, self->log_file, self->instance);
  }

  ret = GST_ELEMENT_CLASS (gst_truehd_mat_parent_class)->change_state (element,
      transition);

  if (transition == GST_STATE_CHANGE_PAUSED_TO_READY) {
    inj_stop (element);
    if (self->in_buffers)
      log_stats (self, "stop");
    reset_state (self, "stop", FALSE);
  }
  return ret;
}

static void
gst_truehd_mat_set_property (GObject * object, guint prop_id,
    const GValue * value, GParamSpec * pspec)
{
  GstTrueHDMat *self = GST_TRUEHD_MAT (object);

  switch (prop_id) {
    case PROP_IEC61937:
      self->iec61937 = g_value_get_boolean (value);
      break;
    case PROP_BYTE_SWAP:
      self->byte_swap = g_value_get_boolean (value);
      break;
    case PROP_PASSTHROUGH:
      self->passthrough = g_value_get_boolean (value);
      break;
    case PROP_MAX_BUFFER_SIZE:
      self->max_buffer_size = g_value_get_uint (value);
      break;
    case PROP_LOG_FILE:
      g_free (self->log_file);
      self->log_file = g_value_dup_string (value);
      break;
    case PROP_OUTPUT_NAME:{
      const gchar *v = g_value_get_string (value);
      if (v && (!strcmp (v, OUT_NAME_TRUEHD) || !strcmp (v, OUT_NAME_TRUE_HD))) {
        g_free (self->output_name);
        self->output_name = g_strdup (v);
      } else {
        g_warning ("truehdmatpack: output-name must be %s or %s", OUT_NAME_TRUEHD,
            OUT_NAME_TRUE_HD);
      }
      break;
    }
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
  }
}

static void
gst_truehd_mat_get_property (GObject * object, guint prop_id, GValue * value,
    GParamSpec * pspec)
{
  GstTrueHDMat *self = GST_TRUEHD_MAT (object);

  switch (prop_id) {
    case PROP_IEC61937:
      g_value_set_boolean (value, self->iec61937);
      break;
    case PROP_BYTE_SWAP:
      g_value_set_boolean (value, self->byte_swap);
      break;
    case PROP_PASSTHROUGH:
      g_value_set_boolean (value, self->passthrough);
      break;
    case PROP_MAX_BUFFER_SIZE:
      g_value_set_uint (value, self->max_buffer_size);
      break;
    case PROP_LOG_FILE:
      g_value_set_string (value, self->log_file);
      break;
    case PROP_OUTPUT_NAME:
      g_value_set_string (value, self->output_name);
      break;
    case PROP_CONFIG_FILE:
      g_value_set_string (value, self->conf_used);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop_id, pspec);
      break;
  }
}

static void
gst_truehd_mat_finalize (GObject * object)
{
  GstTrueHDMat *self = GST_TRUEHD_MAT (object);

  inj_stop (GST_ELEMENT (self));
  tlog (self, "finalize (in_buffers=%" G_GUINT64_FORMAT ", mat_frames=%"
      G_GUINT64_FORMAT ")", self->in_buffers, self->out_frames);
  g_free (self->pk);
  g_byte_array_unref (self->pending);
  g_free (self->log_file);
  g_free (self->output_name);
  g_free (self->conf_used);
  g_free (self->conf_status);
  G_OBJECT_CLASS (gst_truehd_mat_parent_class)->finalize (object);
}

static void
gst_truehd_mat_init (GstTrueHDMat * self)
{
  self->instance = g_atomic_int_add (&instance_counter, 1) + 1;

  /* built-in defaults, overridden by truehdmat.conf (re-read for every element) */
  self->iec61937 = FALSE;
  self->byte_swap = FALSE;
  self->passthrough = FALSE;
  self->max_buffer_size = 0;
  self->log_file = g_strdup (DEFAULT_LOG);
  self->output_name = g_strdup (DEFAULT_OUT_NAME);
  self->inj.mode = INJ_OFF;
  self->inj.au_samples = 960;   /* 4 x 240 = 20 ms, like the DSP's own MAT output */
  self->inj.au_length = 240;
  self->inj.lead_ms = 20;
  self->inj.max_seconds = 0;
  self->inj.watchdog_ms = 1000;
  self->inj.earc_check = INJ_EARC_AUTO;
  self->inj.pcm_clip = TRUE;
  self->inj.disable_file = plugin_disable_path;
  self->debug = FALSE;
  self->stats_seconds = 60;
  read_config (self);
  if (self->debug)
    self->stats_seconds = 5;
  self->inj.stats_seconds = self->stats_seconds;
  self->inj.debug = self->debug;
  if (self->instance == 1)
    maybe_truncate_log (self->log_file);

  self->pk = g_new0 (MatPacker, 1);
  self->pending = g_byte_array_new ();
  reset_state (self, "init", FALSE);

  self->sinkpad = gst_pad_new_from_static_template (&sink_template, "sink");
  gst_pad_set_chain_function (self->sinkpad,
      GST_DEBUG_FUNCPTR (gst_truehd_mat_chain));
  gst_pad_set_event_function (self->sinkpad,
      GST_DEBUG_FUNCPTR (gst_truehd_mat_sink_event));
  gst_element_add_pad (GST_ELEMENT (self), self->sinkpad);

  self->srcpad = gst_pad_new_from_static_template (&src_template, "src");
  gst_pad_use_fixed_caps (self->srcpad);
  gst_element_add_pad (GST_ELEMENT (self), self->srcpad);

  tlog (self, "created (truehdmat %s): %s; iec61937=%d byte-swap=%d "
      "passthrough=%d max-buffer-size=%u output-name=%s log=%s log-level=%s inject=%s "
      "inject-au=%u/%u inject-lead-ms=%u inject-max-seconds=%u inject-watchdog-ms=%u "
      "inject-earc-check=%s stats=%u s", TRUEHDMAT_REV,
      self->conf_status, self->iec61937, self->byte_swap, self->passthrough,
      self->max_buffer_size, self->output_name, self->log_file,
      self->debug ? "debug" : "normal", inj_mode_name (self->inj.mode), self->inj.au_samples,
      self->inj.au_length, self->inj.lead_ms, self->inj.max_seconds, self->inj.watchdog_ms,
      inj_earc_check_name (self->inj.earc_check), self->stats_seconds);
}

static void
gst_truehd_mat_class_init (GstTrueHDMatClass * klass)
{
  GObjectClass *gobject_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);

  gobject_class->set_property = gst_truehd_mat_set_property;
  gobject_class->get_property = gst_truehd_mat_get_property;
  gobject_class->finalize = gst_truehd_mat_finalize;

  g_object_class_install_property (gobject_class, PROP_IEC61937,
      g_param_spec_boolean ("iec61937", "IEC 61937",
          "Emit 61440-byte IEC 61937 bursts (Pa/Pb/Pc/Pd + padding) instead of "
          "raw 61424-byte MAT frames", FALSE,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (gobject_class, PROP_BYTE_SWAP,
      g_param_spec_boolean ("byte-swap", "Byte swap",
          "Swap the bytes of every 16-bit word (little-endian words)", FALSE,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (gobject_class, PROP_PASSTHROUGH,
      g_param_spec_boolean ("passthrough", "Passthrough",
          "Do not pack, forward the TrueHD access units unchanged", FALSE,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (gobject_class, PROP_MAX_BUFFER_SIZE,
      g_param_spec_uint ("max-buffer-size", "Max buffer size",
          "Split each output frame into buffers of at most this many bytes "
          "(0 = one buffer per frame)", 0, G_MAXUINT, 0,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (gobject_class, PROP_LOG_FILE,
      g_param_spec_string ("log-file", "Log file",
          "Status log file (\"none\" disables)", DEFAULT_LOG,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (gobject_class, PROP_OUTPUT_NAME,
      g_param_spec_string ("output-name", "Output caps name",
          "Caps name of the packed output: " OUT_NAME_TRUEHD " (codec \"truehd\" "
          "for audiooutputd) or " OUT_NAME_TRUE_HD, DEFAULT_OUT_NAME,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
  g_object_class_install_property (gobject_class, PROP_CONFIG_FILE,
      g_param_spec_string ("config-file", "Config file",
          "Config file that was read when the element was created", NULL,
          G_PARAM_READABLE | G_PARAM_STATIC_STRINGS));

  gst_element_class_add_static_pad_template (element_class, &sink_template);
  gst_element_class_add_static_pad_template (element_class, &src_template);
  gst_element_class_set_static_metadata (element_class,
      "TrueHD MAT packer", "Codec/Parser/Audio",
      "Packs Dolby TrueHD access units into MAT frames (IEC 61937-9)",
      "TrueHD Passthrough");

  element_class->change_state = GST_DEBUG_FUNCPTR (gst_truehd_mat_change_state);
}

static gboolean
plugin_init (GstPlugin * plugin)
{
  const gchar *fn = gst_plugin_get_filename (plugin);

  GST_DEBUG_CATEGORY_INIT (truehdmat_debug, "truehdmat", 0, "TrueHD MAT packer");
  if (fn) {
    gchar *dir = g_path_get_dirname (fn);
    plugin_conf_path = g_build_filename (dir, "truehdmat.conf", NULL);
    plugin_disable_path = g_build_filename (dir, DISABLE_FILE, NULL);
    g_free (dir);
  }
  return gst_element_register (plugin, "truehdmatpack", GST_RANK_PRIMARY + 1,
      GST_TYPE_TRUEHD_MAT);
}

GST_PLUGIN_DEFINE (GST_VERSION_MAJOR, GST_VERSION_MINOR, truehdmat,
    "TrueHD to MAT frame packer", plugin_init, PLUGIN_VERSION, "LGPL",
    "TrueHD Passthrough", "https://github.com/SKrissel/webos-truehd-passthrough")
