/* pausetest - runs a gst-launch style pipeline (argv[1]) and pauses it several times, like the
 * player does while buffering. Only used in test/run-inject-tests.sh (PC). LGPL-2.1+.
 * usage: pausetest "PIPELINE" PAUSES PAUSE_MS PLAY_MS */
#include <gst/gst.h>
#include <stdlib.h>

int
main (int argc, char **argv)
{
  GError *err = NULL;
  GstElement *p;
  int i;

  gst_init (&argc, &argv);
  if (argc < 5)
    return 2;
  p = gst_parse_launch (argv[1], &err);
  if (!p || err) {
    g_printerr ("%s\n", err ? err->message : "parse error");
    return 1;
  }
  gst_element_set_state (p, GST_STATE_PLAYING);
  if (gst_element_get_state (p, NULL, NULL, 10 * GST_SECOND) != GST_STATE_CHANGE_SUCCESS)
    return 1;
  for (i = 0; i < atoi (argv[2]); i++) {
    g_usleep (atoi (argv[4]) * 1000 + i * 7000);
    gst_element_set_state (p, GST_STATE_PAUSED);
    g_usleep (atoi (argv[3]) * 1000);
    gst_element_set_state (p, GST_STATE_PLAYING);
  }
  g_usleep (atoi (argv[4]) * 1000);
  gst_element_set_state (p, GST_STATE_NULL);
  gst_object_unref (p);
  return 0;
}
