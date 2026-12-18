/* Test elements for test/run-inject-tests.sh (PC only, never on the TV). LGPL-2.1+.
 * lgtestslowsink  - test sink for the injection watchdog: behaves like fakesink, but
 *                   render() sleeps 300 ms for every buffer carrying the LG "ES" flag (0x200000).
 * lgtestdummycaps - pass-through; before the first caps it sends placeholder caps
 *                   (DUMMY=1, like lgaudiodec at every start) and holds the real caps back for
 *                   300 ms, so that the injection has already queued bursts meanwhile. */
#define PACKAGE "lgtestslowsink"
#include <gst/gst.h>
#include <gst/base/gstbasesink.h>

#define ES_FLAG 0x200000

typedef struct { GstBaseSink parent; } LgTestSlowSink;
typedef struct { GstBaseSinkClass parent_class; } LgTestSlowSinkClass;

G_DEFINE_TYPE (LgTestSlowSink, lgtest_slow_sink, GST_TYPE_BASE_SINK);

static GstStaticPadTemplate sink_tmpl = GST_STATIC_PAD_TEMPLATE ("sink",
    GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

static GstFlowReturn
render (GstBaseSink * bs, GstBuffer * buf)
{
  if (GST_MINI_OBJECT_FLAGS (buf) & ES_FLAG)
    g_usleep (300000);
  return GST_FLOW_OK;
}

static void
lgtest_slow_sink_class_init (LgTestSlowSinkClass * k)
{
  GstElementClass *ec = GST_ELEMENT_CLASS (k);
  gst_element_class_add_static_pad_template (ec, &sink_tmpl);
  gst_element_class_set_static_metadata (ec, "lgtest slow sink", "Sink", "test only", "lgtest");
  GST_BASE_SINK_CLASS (k)->render = render;
}

static void
lgtest_slow_sink_init (LgTestSlowSink * s)
{
  gst_base_sink_set_sync (GST_BASE_SINK (s), TRUE);
}

typedef struct { GstElement parent; GstPad *sink, *src; gboolean sent; } LgTestDummyCaps;
typedef struct { GstElementClass parent_class; } LgTestDummyCapsClass;

G_DEFINE_TYPE (LgTestDummyCaps, lgtest_dummy_caps, GST_TYPE_ELEMENT);

static GstStaticPadTemplate dc_sink_tmpl = GST_STATIC_PAD_TEMPLATE ("sink",
    GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);
static GstStaticPadTemplate dc_src_tmpl = GST_STATIC_PAD_TEMPLATE ("src",
    GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

static GstFlowReturn
dc_chain (GstPad * pad, GstObject * parent, GstBuffer * buf)
{
  return gst_pad_push (((LgTestDummyCaps *) parent)->src, buf);
}

static gboolean
dc_event (GstPad * pad, GstObject * parent, GstEvent * ev)
{
  LgTestDummyCaps *d = (LgTestDummyCaps *) parent;

  if (GST_EVENT_TYPE (ev) == GST_EVENT_CAPS && !d->sent) {
    d->sent = TRUE;
    /* both placeholder variants seen on the TV */
    gst_pad_push_event (d->src, gst_event_new_caps (gst_caps_from_string
            ("audio/x-raw, format=(string)S8, layout=(string)interleaved, rate=(int)48000, "
                "channels=(int)8, channel-mask=(bitmask)0xc3f")));
    g_usleep (150000);
    gst_pad_push_event (d->src, gst_event_new_caps (gst_caps_from_string
            ("audio/x-raw, format=(string)S8, layout=(string)interleaved, rate=(int)8000, "
                "channels=(int)1, DUMMY=(int)1, BYPASS=(int)0")));
    g_usleep (150000);
  }
  return gst_pad_event_default (pad, parent, ev);
}

static void
lgtest_dummy_caps_class_init (LgTestDummyCapsClass * k)
{
  GstElementClass *ec = GST_ELEMENT_CLASS (k);
  gst_element_class_add_static_pad_template (ec, &dc_sink_tmpl);
  gst_element_class_add_static_pad_template (ec, &dc_src_tmpl);
  gst_element_class_set_static_metadata (ec, "lgtest dummy caps", "Filter", "test only", "lgtest");
}

static void
lgtest_dummy_caps_init (LgTestDummyCaps * d)
{
  d->sink = gst_pad_new_from_static_template (&dc_sink_tmpl, "sink");
  d->src = gst_pad_new_from_static_template (&dc_src_tmpl, "src");
  gst_pad_set_chain_function (d->sink, dc_chain);
  gst_pad_set_event_function (d->sink, dc_event);
  GST_PAD_SET_PROXY_CAPS (d->sink);
  GST_PAD_SET_PROXY_CAPS (d->src);
  gst_element_add_pad (GST_ELEMENT (d), d->sink);
  gst_element_add_pad (GST_ELEMENT (d), d->src);
}

/* lgtestzeropts - pass-through that looks like lgaudiodec after a seek to 10 s: segment starts
 * at 10 s, but all PCM buffers carry pts 0. */
typedef struct { GstElement parent; GstPad *sink, *src; } LgTestZeroPts;
typedef struct { GstElementClass parent_class; } LgTestZeroPtsClass;

G_DEFINE_TYPE (LgTestZeroPts, lgtest_zero_pts, GST_TYPE_ELEMENT);

static GstFlowReturn
zp_chain (GstPad * pad, GstObject * parent, GstBuffer * buf)
{
  buf = gst_buffer_make_writable (buf);
  GST_BUFFER_PTS (buf) = 0;
  g_usleep (9500);              /* real time, like the back-pressure of LG's renderer */
  return gst_pad_push (((LgTestZeroPts *) parent)->src, buf);
}

static gboolean
zp_event (GstPad * pad, GstObject * parent, GstEvent * ev)
{
  if (GST_EVENT_TYPE (ev) == GST_EVENT_SEGMENT) {
    GstSegment seg;
    gst_event_copy_segment (ev, &seg);
    gst_event_unref (ev);
    seg.start = seg.time = seg.position = 10 * GST_SECOND;
    ev = gst_event_new_segment (&seg);
  }
  return gst_pad_event_default (pad, parent, ev);
}

static void
lgtest_zero_pts_class_init (LgTestZeroPtsClass * k)
{
  GstElementClass *ec = GST_ELEMENT_CLASS (k);
  gst_element_class_add_static_pad_template (ec, &dc_sink_tmpl);
  gst_element_class_add_static_pad_template (ec, &dc_src_tmpl);
  gst_element_class_set_static_metadata (ec, "lgtest zero pts", "Filter", "test only", "lgtest");
}

static void
lgtest_zero_pts_init (LgTestZeroPts * d)
{
  d->sink = gst_pad_new_from_static_template (&dc_sink_tmpl, "sink");
  d->src = gst_pad_new_from_static_template (&dc_src_tmpl, "src");
  gst_pad_set_chain_function (d->sink, zp_chain);
  gst_pad_set_event_function (d->sink, zp_event);
  GST_PAD_SET_PROXY_CAPS (d->sink);
  GST_PAD_SET_PROXY_CAPS (d->src);
  gst_element_add_pad (GST_ELEMENT (d), d->sink);
  gst_element_add_pad (GST_ELEMENT (d), d->src);
}

static gboolean
plugin_init (GstPlugin * p)
{
  return gst_element_register (p, "lgtestslowsink", GST_RANK_NONE, lgtest_slow_sink_get_type ())
      && gst_element_register (p, "lgtestdummycaps", GST_RANK_NONE, lgtest_dummy_caps_get_type ())
      && gst_element_register (p, "lgtestzeropts", GST_RANK_NONE, lgtest_zero_pts_get_type ());
}

GST_PLUGIN_DEFINE (GST_VERSION_MAJOR, GST_VERSION_MINOR, lgtestslowsink, "test sink",
    plugin_init, "1.0", "LGPL", "lgtest", "https://localhost/lgtest")
