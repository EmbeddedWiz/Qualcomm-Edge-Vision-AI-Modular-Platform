// One-off probe (project tree, not shipped): what does the appsink actually
// hand us after a decoder — is there a GstVideoMeta, and what are its
// offsets/strides? Mirrors the app's uridecodebin+appsink shape and prints
// the caps format, mapped size, meta presence and per-plane geometry for
// the first few samples. Used to verify the I420 tight-packing
// fix against the qcom stack (Venus V4L2 = NV12, avdec = I420).
#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <gst/video/video.h>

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

int main(int argc, char** argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: probe_meta <file> <hw|sw>\n");
        return 2;
    }
    const char* file = argv[1];
    const int sw = strcmp(argv[2], "sw") == 0;
    alarm(30);
    gst_init(NULL, NULL);
    if (sw) {
        GstRegistry* reg = gst_registry_get();
        GstPluginFeature* f = gst_registry_lookup_feature(reg, "avdec_h264");
        if (f) { gst_plugin_feature_set_rank(f, GST_RANK_PRIMARY + 10); gst_object_unref(f); }
        f = gst_registry_lookup_feature(reg, "v4l2h264dec");
        if (f) { gst_plugin_feature_set_rank(f, GST_RANK_NONE); gst_object_unref(f); }
        f = gst_registry_lookup_feature(reg, "avdec_h265");
        if (f) { gst_plugin_feature_set_rank(f, GST_RANK_PRIMARY + 10); gst_object_unref(f); }
        f = gst_registry_lookup_feature(reg, "v4l2h265dec");
        if (f) { gst_plugin_feature_set_rank(f, GST_RANK_NONE); gst_object_unref(f); }
    }

    GstElement* pipeline = gst_pipeline_new("probe");
    GstElement* dec = gst_element_factory_make("uridecodebin", "dec");
    GstElement* sink = gst_element_factory_make("appsink", "videosink");
    GstCaps* wanted = gst_caps_from_string(
        "video/x-raw, format=(string){NV12, I420}");
    g_object_set(sink, "emit-signals", FALSE, "sync", FALSE, "max-buffers", 1,
                 "drop", TRUE, "caps", wanted, NULL);
    gst_caps_unref(wanted);
    gchar* uri = gst_filename_to_uri(file, NULL);
    g_object_set(dec, "uri", uri, NULL);
    g_free(uri);
    gst_bin_add_many(GST_BIN(pipeline), dec, sink, NULL);
    g_signal_connect(dec, "pad-added", G_CALLBACK(on_pad), pipeline);

    if (gst_element_set_state(pipeline, GST_STATE_PLAYING)
        == GST_STATE_CHANGE_FAILURE) {
        fprintf(stderr, "pipeline failed\n");
        return 1;
    }
    for (int i = 0; i < 5; ++i) {
        GstSample* s = gst_app_sink_try_pull_sample(GST_APP_SINK(sink),
                                                    10 * GST_SECOND);
        if (!s) {
            fprintf(stderr, "pull %d: no sample\n", i);
            break;
        }
        GstBuffer* b = gst_sample_get_buffer(s);
        GstCaps* caps = gst_sample_get_caps(s);
        const GstStructure* st = gst_caps_get_structure(caps, 0);
        int w = 0, h = 0;
        gst_structure_get_int(st, "width", &w);
        gst_structure_get_int(st, "height", &h);
        const char* fmt = gst_structure_get_string(st, "format");
        GstVideoMeta* meta = gst_buffer_get_video_meta(b);
        GstMapInfo map;
        gboolean mapped = gst_buffer_map(b, &map, GST_MAP_READ);
        printf("sample %d fmt=%s %dx%d size=%zu mapped=%d", i, fmt, w, h,
               (size_t)gst_buffer_get_size(b), (int)mapped);
        if (meta) {
            printf(" META n_planes=%u", meta->n_planes);
            for (guint p = 0; p < meta->n_planes; ++p)
                printf(" p%u(off=%zu,str=%d)", p, (size_t)meta->offset[p],
                       meta->stride[p]);
        } else {
            printf(" NO_META");
        }
        if (mapped) {
            /* The production tight formulas. */
            const int chromaRows = (h + 1) / 2;
            const size_t tight = (size_t)map.size / (size_t)(h + chromaRows);
            printf(" map.size=%zu tight_stride=%zu", (size_t)map.size, tight);
            gst_buffer_unmap(b, &map);
        }
        printf("\n");
        fflush(stdout);
        gst_sample_unref(s);
    }
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pipeline);
    return 0;
}
