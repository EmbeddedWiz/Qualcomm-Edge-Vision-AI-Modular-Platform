// One-off probe (project tree, not shipped): which seek formulation survives
// the qcom Venus V4L2 decoder? Builds the same uridecodebin+appsink pipeline
// as GstVideoFileSource and tries one mode per run. alarm() turns a wedged
// gst_element_seek into a distinguishable signal death.
//
// modes: 0 = FLUSH|ACCURATE while PLAYING (old doSeek)
//        1 = FLUSH|ACCURATE on fresh PAUSED preroll (rebuild path)
//        2 = ACCURATE only (non-flush) while PLAYING
//        3 = FLUSH|ACCURATE at PLAYING with the SOFTWARE decoder (control)
#include <gst/app/gstappsink.h>
#include <gst/gst.h>

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void on_pad(GstElement*, GstPad* pad, gpointer pipeline)
{
    GstCaps* caps = gst_pad_query_caps(pad, NULL);
    if (!caps)
        return;
    const GstStructure* st = gst_caps_get_structure(caps, 0);
    const gchar* name = st ? gst_structure_get_name(st) : NULL;
    GstElement* sink = NULL;
    if (name && g_str_has_prefix(name, "video/"))
        sink = gst_bin_get_by_name(GST_BIN(pipeline), "videosink");
    else if (name && g_str_has_prefix(name, "audio/")) {
        sink = gst_element_factory_make("fakesink", NULL);
        g_object_set(sink, "sync", FALSE, NULL);
        gst_bin_add(GST_BIN(pipeline), sink);
    }
    gst_caps_unref(caps);
    if (!sink)
        return;
    GstPad* sp = gst_element_get_static_pad(sink, "sink");
    gst_pad_link(pad, sp);
    gst_object_unref(sp);
    gst_element_sync_state_with_parent(sink);
    gst_object_unref(sink);
}

static gint64 pull_for(GstElement* sink, int ms, int* frames)
{
    GstClockTime end = gst_util_get_timestamp() + (GstClockTime)ms * GST_MSECOND;
    gint64 last = -1;
    while (gst_util_get_timestamp() < end) {
        GstSample* s = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 50 * GST_MSECOND);
        if (s) {
            GstBuffer* b = gst_sample_get_buffer(s);
            if (b && GST_BUFFER_PTS_IS_VALID(b))
                last = (gint64)(GST_BUFFER_PTS(b) / GST_MSECOND);
            (*frames)++;
            gst_sample_unref(s);
        }
    }
    return last;
}

int main(int argc, char** argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: probe_seek <file> <mode 0..3>\n");
        return 2;
    }
    const char* file = argv[1];
    const int mode = atoi(argv[2]);
    alarm(20);

    gst_init(NULL, NULL);
    if (mode == 3) {
        GstRegistry* reg = gst_registry_get();
        GstPluginFeature* sw = gst_registry_lookup_feature(reg, "avdec_h264");
        GstPluginFeature* hw = gst_registry_lookup_feature(reg, "v4l2h264dec");
        if (sw) gst_plugin_feature_set_rank(sw, GST_RANK_PRIMARY + 10);
        if (hw) gst_plugin_feature_set_rank(hw, GST_RANK_NONE);
    }

    GstElement* pipeline = gst_pipeline_new("probe");
    GstElement* dec = gst_element_factory_make("uridecodebin", "dec");
    GstElement* sink = gst_element_factory_make("appsink", "videosink");
    g_object_set(sink, "emit-signals", FALSE, "sync", TRUE, "max-buffers", 1,
                 "drop", TRUE, NULL);
    gchar* uri = gst_filename_to_uri(file, NULL);
    g_object_set(dec, "uri", uri, NULL);
    g_free(uri);
    gst_bin_add_many(GST_BIN(pipeline), dec, sink, NULL);
    g_signal_connect(dec, "pad-added", G_CALLBACK(on_pad), pipeline);

    gst_element_set_state(pipeline, GST_STATE_PAUSED);
    GstStateChangeReturn pr = gst_element_get_state(pipeline, NULL, NULL, 5 * GST_SECOND);
    gint64 dur = 0;
    gst_element_query_duration(pipeline, GST_FORMAT_TIME, &dur);
    const gint64 mid = dur / 2;
    printf("preroll=%d duration=%lld mid=%lld\n", (int)pr, (long long)(dur / GST_MSECOND),
           (long long)(mid / GST_MSECOND));
    fflush(stdout);

    // Modes 0/1/3 pin the FLUSH formulation; everything else (2, 4-16) must
    // test the NON-flush one that production aims for.
    GstSeekFlags flags = GST_SEEK_FLAG_ACCURATE;
    if (mode == 0 || mode == 1 || mode == 3)
        flags = GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE;

    gint64 target = mid;
    if (mode == 5)
        target = 2000 * GST_MSECOND;   // backward seek (pre-seek reaches ~10 s)

    if (mode == 1) {
        gint64 t0 = gst_util_get_timestamp();
        gst_element_seek(pipeline, 1.0, GST_FORMAT_TIME, flags, GST_SEEK_TYPE_SET, target,
                         GST_SEEK_TYPE_NONE, GST_CLOCK_TIME_NONE);
        printf("seek_returned after %lld ms\n",
               (long long)((gst_util_get_timestamp() - t0) / GST_MSECOND));
        fflush(stdout);
        gst_element_get_state(pipeline, NULL, NULL, 2 * GST_SECOND);
        gst_element_set_state(pipeline, GST_STATE_PLAYING);
    } else if (mode >= 7 && mode <= 10) {
        // The app's exact shape (the seek wedge): play ~0.5 s, request
        // PAUSED, seek with no pause wait. Mode 7 = no pulls between pause
        // and seek; 8 = 50 ms pull (the worker's poll cadence); 9 = the
        // PLAYING-first alternative; 10 = mode 7 with the app's sink caps.
        if (mode == 10) {
            GstCaps* c = gst_caps_from_string(
                "video/x-raw, format=(string){NV12, I420}");
            g_object_set(sink, "caps", c, NULL);
            gst_caps_unref(c);
        }
        gst_element_set_state(pipeline, GST_STATE_PLAYING);
        int before = 0;
        pull_for(sink, 500, &before);
        gst_element_set_state(pipeline, GST_STATE_PAUSED);
        if (mode == 8) {
            int gap = 0;
            pull_for(sink, 50, &gap);
        }
        if (mode == 9)
            gst_element_set_state(pipeline, GST_STATE_PLAYING);
        printf("pre_seek_frames=%d mode=%d\n", before, mode);
        fflush(stdout);
        gint64 t0 = gst_util_get_timestamp();
        gboolean ok = gst_element_seek(pipeline, 1.0, GST_FORMAT_TIME, flags,
                                       GST_SEEK_TYPE_SET, target, GST_SEEK_TYPE_NONE,
                                       GST_CLOCK_TIME_NONE);
        printf("seek_ret=%d after %lld ms\n", (int)ok,
               (long long)((gst_util_get_timestamp() - t0) / GST_MSECOND));
        fflush(stdout);
        if (mode != 9)
            gst_element_set_state(pipeline, GST_STATE_PLAYING);
    } else if (mode == 17 || mode == 18) {
        // Production alternative: never seek from PAUSED after pulls.
        // 17 = pause with a post-pause pull (the wedge history) -> PLAYING
        // -> wait for a sample -> non-flush seek; 18 = same without the
        // sample wait (state alone).
        gst_element_set_state(pipeline, GST_STATE_PLAYING);
        int before = 0;
        pull_for(sink, 500, &before);
        gst_element_set_state(pipeline, GST_STATE_PAUSED);
        int gap = 0;
        pull_for(sink, 100, &gap);
        gst_element_set_state(pipeline, GST_STATE_PLAYING);
        int resume = 0;
        if (mode == 17)
            pull_for(sink, 200, &resume);
        printf("pre_seek_frames=%d gap=%d resume=%d mode=%d\n", before, gap,
               resume, mode);
        fflush(stdout);
        gint64 t0 = gst_util_get_timestamp();
        gboolean ok = gst_element_seek(pipeline, 1.0, GST_FORMAT_TIME, flags,
                                       GST_SEEK_TYPE_SET, target, GST_SEEK_TYPE_NONE,
                                       GST_CLOCK_TIME_NONE);
        printf("seek_ret=%d after %lld ms\n", (int)ok,
               (long long)((gst_util_get_timestamp() - t0) / GST_MSECOND));
        fflush(stdout);
    } else if (mode == 16) {
        // Parameter matrix: argv[3] = pre-play ms, argv[4] = paused pull ms.
        // Finds which history makes the paused non-flush seek survive.
        const int playMs = argc > 3 ? atoi(argv[3]) : 500;
        const int pullMs = argc > 4 ? atoi(argv[4]) : 0;
        gst_element_set_state(pipeline, GST_STATE_PLAYING);
        int before = 0;
        pull_for(sink, playMs, &before);
        gst_element_set_state(pipeline, GST_STATE_PAUSED);
        int gap = 0;
        if (pullMs > 0)
            pull_for(sink, pullMs, &gap);
        printf("pre_seek_frames=%d playMs=%d pullMs=%d gap=%d\n", before,
               playMs, pullMs, gap);
        fflush(stdout);
        gint64 t0 = gst_util_get_timestamp();
        gboolean ok = gst_element_seek(pipeline, 1.0, GST_FORMAT_TIME, flags,
                                       GST_SEEK_TYPE_SET, target, GST_SEEK_TYPE_NONE,
                                       GST_CLOCK_TIME_NONE);
        printf("seek_ret=%d after %lld ms\n", (int)ok,
               (long long)((gst_util_get_timestamp() - t0) / GST_MSECOND));
        fflush(stdout);
        gst_element_set_state(pipeline, GST_STATE_PLAYING);
    } else if (mode >= 11 && mode <= 15) {
        // Settling formulas after the PAUSED request: 11 = bounded get_state
        // wait, 12 = 100 ms sleep, 13 = 500 ms sleep (all three wedge);
        // 14 = one zero-timeout appsink pull (releases the sink preroll),
        // 15 = one 50 ms pull.
        gst_element_set_state(pipeline, GST_STATE_PLAYING);
        int before = 0;
        pull_for(sink, 500, &before);
        gst_element_set_state(pipeline, GST_STATE_PAUSED);
        gint64 t1 = gst_util_get_timestamp();
        if (mode == 11) {
            GstState st = GST_STATE_VOID_PENDING;
            GstStateChangeReturn gr =
                gst_element_get_state(pipeline, &st, NULL, GST_SECOND);
            printf("get_state ret=%d state=%d after %lld ms\n", (int)gr,
                   (int)st,
                   (long long)((gst_util_get_timestamp() - t1) / GST_MSECOND));
        } else if (mode == 14) {
            GstSample* s =
                gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 0);
            printf("zero pull sample=%d\n", s != NULL);
            if (s)
                gst_sample_unref(s);
        } else if (mode == 15) {
            int gap = 0;
            pull_for(sink, 50, &gap);
        } else {
            g_usleep(mode == 12 ? 100000 : 500000);
        }
        printf("pre_seek_frames=%d mode=%d\n", before, mode);
        fflush(stdout);
        gint64 t0 = gst_util_get_timestamp();
        gboolean ok = gst_element_seek(pipeline, 1.0, GST_FORMAT_TIME, flags,
                                       GST_SEEK_TYPE_SET, target, GST_SEEK_TYPE_NONE,
                                       GST_CLOCK_TIME_NONE);
        printf("seek_ret=%d after %lld ms\n", (int)ok,
               (long long)((gst_util_get_timestamp() - t0) / GST_MSECOND));
        fflush(stdout);
        if (mode != 9)
            gst_element_set_state(pipeline, GST_STATE_PLAYING);
    } else if (mode == 4 || mode == 6) {
        // paused non-flush seek: play 1 s, pause, seek, pull while PAUSED,
        // then resume and pull again. Mode 6 skips the get_state wait, the
        // way the GUI's async pause() + an immediate worker seek race it.
        gst_element_set_state(pipeline, GST_STATE_PLAYING);
        int before = 0;
        pull_for(sink, 1000, &before);
        gst_element_set_state(pipeline, GST_STATE_PAUSED);
        if (mode == 4)
            gst_element_get_state(pipeline, NULL, NULL, 2 * GST_SECOND);
        printf("pre_seek_frames=%d (paused, %s)\n", before,
               mode == 4 ? "waited" : "not waited");
        fflush(stdout);
        gint64 t0 = gst_util_get_timestamp();
        gboolean ok = gst_element_seek(pipeline, 1.0, GST_FORMAT_TIME, flags,
                                       GST_SEEK_TYPE_SET, target, GST_SEEK_TYPE_NONE,
                                       GST_CLOCK_TIME_NONE);
        printf("seek_ret=%d after %lld ms\n", (int)ok,
               (long long)((gst_util_get_timestamp() - t0) / GST_MSECOND));
        fflush(stdout);
        int pausedFrames = 0;
        gint64 pausedLast = pull_for(sink, mode == 4 ? 3000 : 500, &pausedFrames);
        printf("paused_pull_frames=%d last_pts=%lld\n", pausedFrames,
               (long long)pausedLast);
        fflush(stdout);
        gst_element_set_state(pipeline, GST_STATE_PLAYING);
    } else {
        gst_element_set_state(pipeline, GST_STATE_PLAYING);
        int before = 0;
        pull_for(sink, mode == 5 ? 10000 : 1000, &before);
        printf("pre_seek_frames=%d\n", before);
        fflush(stdout);
        gint64 t0 = gst_util_get_timestamp();
        gboolean ok = gst_element_seek(pipeline, 1.0, GST_FORMAT_TIME, flags,
                                       GST_SEEK_TYPE_SET, target, GST_SEEK_TYPE_NONE,
                                       GST_CLOCK_TIME_NONE);
        printf("seek_ret=%d after %lld ms\n", (int)ok,
               (long long)((gst_util_get_timestamp() - t0) / GST_MSECOND));
        fflush(stdout);
    }

    int frames = 0;
    gint64 last = pull_for(sink, mode == 4 ? 2000 : (mode == 6 ? 5000 : 8000),
                           &frames);
    printf("post_seek_frames=%d last_pts=%lld\n", frames, (long long)last);
    fflush(stdout);

    if (mode == 6) {
        // The app restores PAUSED after the reveal, then teardown on close:
        // both steps must not wedge either (the close hang).
        gst_element_set_state(pipeline, GST_STATE_PAUSED);
        int again = 0;
        pull_for(sink, 300, &again);
        printf("after_pause_frames=%d\n", again);
        fflush(stdout);
    }

    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pipeline);
    printf("DONE\n");
    return 0;
}
