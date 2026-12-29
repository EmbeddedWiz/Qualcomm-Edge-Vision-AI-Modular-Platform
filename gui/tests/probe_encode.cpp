// One-off encode/transport benchmark probe (project tree, not shipped; not a
// ctest). GUI broadcast channel, Venus H.265 encoder behind /dev/video18.
//
// Build (board; GStreamer dev headers present):
//   g++ -O2 -std=c++17 -pthread probe_encode.cpp -o probe_encode \
//       $(pkg-config --cflags --libs gstreamer-1.0 gstreamer-app-1.0 \
//         gstreamer-video-1.0)
//
// Usage:
//   probe_encode --codec h265 [--width 1280 --height 720] [--fps 30]
//                [--seconds 15] [--bitrate 2000] [--gop 60] [--rtp]
//                [--convert] [--fps 0] [--label hw265]
//
//   default: synthetic NV12 frames are pushed at --fps (production shape);
//            the probe reports submit->encoded-buffer latency percentiles,
//            CPU (all threads), bitrate and encoded fps.
//   --fps 0: free-run (throughput headroom); latency is meaningless, fps is.
//   --convert: frames are generated as RGBx and run through videoconvert
//            before the encoder (an upper bound for the future GUI capture
//            path; production will convert RGB32->NV12 with NEON).
//   --rtp: the encoded stream additionally goes rtph265pay -> udpsink
//            (127.0.0.1) -> udpsrc -> depay -> v4l2h265dec -> appsink in the
//            same pipeline: loopback transport+decode latency on top of
//            encode, the closest local proxy for the control console.
//
// One RESULT line goes to stdout; everything else is silent.
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>

#include <sys/resource.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

struct Args {
    std::string codec = "h265";
    std::string label = "enc";
    int width = 1280;
    int height = 720;
    double fps = 30.0;   // 0 = free-run
    double seconds = 15.0;
    int bitrateKbps = 2000;
    int gop = 60;
    bool cbr = false;
    bool rtp = false;
    bool convert = false;
};

bool parseArgs(int argc, char** argv, Args& a)
{
    for (int i = 1; i < argc; ++i) {
        const std::string k = argv[i];
        const auto next = [&]() -> const char* {
            return i + 1 < argc ? argv[++i] : nullptr;
        };
        if (k == "--codec") {
            const char* v = next();
            if (!v) return false;
            a.codec = v;
        } else if (k == "--label") {
            const char* v = next();
            if (!v) return false;
            a.label = v;
        } else if (k == "--width") {
            const char* v = next();
            if (!v) return false;
            a.width = std::atoi(v);
        } else if (k == "--height") {
            const char* v = next();
            if (!v) return false;
            a.height = std::atoi(v);
        } else if (k == "--fps") {
            const char* v = next();
            if (!v) return false;
            a.fps = std::atof(v);
        } else if (k == "--seconds") {
            const char* v = next();
            if (!v) return false;
            a.seconds = std::atof(v);
        } else if (k == "--bitrate") {
            const char* v = next();
            if (!v) return false;
            a.bitrateKbps = std::atoi(v);
        } else if (k == "--gop") {
            const char* v = next();
            if (!v) return false;
            a.gop = std::atoi(v);
        } else if (k == "--cbr") {
            a.cbr = true;
        } else if (k == "--rtp") {
            a.rtp = true;
        } else if (k == "--convert") {
            a.convert = true;
        } else {
            std::fprintf(stderr, "unknown arg %s\n", k.c_str());
            return false;
        }
    }
    return a.width > 0 && a.height > 0 && a.fps >= 0 && a.seconds > 0;
}

double wallUs()
{
    return double(g_get_monotonic_time());
}

double cpuPctSince(const struct rusage& a, const struct rusage& b,
                   double wallMs)
{
    const double user = double(b.ru_utime.tv_sec - a.ru_utime.tv_sec)
        + double(b.ru_utime.tv_usec - a.ru_utime.tv_usec) / 1e6;
    const double sys = double(b.ru_stime.tv_sec - a.ru_stime.tv_sec)
        + double(b.ru_stime.tv_usec - a.ru_stime.tv_usec) / 1e6;
    return wallMs > 0 ? 100.0 * (user + sys) / (wallMs / 1000.0) : 0.0;
}

long rssMb(const struct rusage& ru)
{
    return ru.ru_maxrss / 1024;
}

// Moving bars on a gradient: real motion for P-frames, cheap to generate.
void fillNv12(std::vector<std::uint8_t>& nv12, int w, int h, int frame)
{
    const std::size_t ySize = std::size_t(w) * std::size_t(h);
    const std::size_t uvSize = std::size_t(w) * std::size_t((h + 1) / 2);
    nv12.resize(ySize + uvSize);
    const int shift = frame * 4;
    for (int r = 0; r < h; ++r) {
        std::uint8_t* row = nv12.data() + std::size_t(r) * std::size_t(w);
        for (int c = 0; c < w; ++c) {
            const int x = (c + shift) % w;
            const int band = x < w / 3 ? 64 : (x < 2 * w / 3 ? 128 : 192);
            row[c] = std::uint8_t(band + (r * 32) / h);
        }
    }
    std::memset(nv12.data() + ySize, 128, uvSize);
}

void fillRgbx(std::vector<std::uint8_t>& rgb, int w, int h, int frame)
{
    rgb.resize(std::size_t(w) * std::size_t(h) * 4);
    const int shift = frame * 4;
    for (int r = 0; r < h; ++r) {
        std::uint8_t* row = rgb.data() + std::size_t(r) * std::size_t(w) * 4;
        for (int c = 0; c < w; ++c) {
            const int x = (c + shift) % w;
            const int band = x < w / 3 ? 64 : (x < 2 * w / 3 ? 128 : 192);
            const std::uint8_t g = std::uint8_t(band + (r * 32) / h);
            row[c * 4 + 0] = g;
            row[c * 4 + 1] = g;
            row[c * 4 + 2] = g;
            row[c * 4 + 3] = 255;
        }
    }
}

struct SinkStats {
    std::vector<double> latMs;
    std::uint64_t bytes = 0;
    std::uint64_t frames = 0;
    double firstOutMs = -1.0;
};

// `stopAt` is a wallUs() deadline: after it, a silent sink ends the drain.
void drainSink(GstElement* sink, SinkStats& st, double startUs,
               std::atomic<bool>& producing, double stopAtUs)
{
    while (true) {
        GstSample* sample = gst_app_sink_try_pull_sample(
            GST_APP_SINK(sink), 200 * GST_MSECOND);
        if (sample == nullptr) {
            if (!producing.load() && wallUs() > stopAtUs)
                break;
            if (gst_app_sink_is_eos(GST_APP_SINK(sink)))
                break;
            continue;
        }
        GstBuffer* buf = gst_sample_get_buffer(sample);
        if (buf != nullptr) {
            const double now = wallUs();
            ++st.frames;
            st.bytes += gst_buffer_get_size(buf);
            if (st.frames == 1)
                st.firstOutMs = (now - startUs) / 1000.0;
            if (GST_BUFFER_PTS_IS_VALID(buf)) {
                const double submittedUs = double(GST_BUFFER_PTS(buf)) / 1000.0;
                st.latMs.push_back((now - submittedUs) / 1000.0);
            }
        }
        gst_sample_unref(sample);
    }
}

double pct(std::vector<double> v, double p)
{
    if (v.empty())
        return 0.0;
    std::sort(v.begin(), v.end());
    const std::size_t i =
        std::min(v.size() - 1, std::size_t(p * double(v.size() - 1)));
    return v[i];
}

void printLatencies(const char* name, const std::vector<double>& all)
{
    std::vector<double> v = all;
    if (v.size() > 10)
        v.erase(v.begin(), v.begin() + 10); // startup warm-up
    std::printf(" %sP50=%.1f %sP95=%.1f %sMax=%.1f", name, pct(v, 0.50),
                name, pct(v, 0.95), name, pct(v, 1.0));
}

GstElement* make(const char* factory, const char* name = nullptr)
{
    return gst_element_factory_make(factory, name);
}

} // namespace

int main(int argc, char** argv)
{
    gst_init(nullptr, nullptr);
    Args a;
    if (!parseArgs(argc, argv, a)) {
        std::fprintf(stderr,
                     "usage: probe_encode --codec h265|h264 [--width W] "
                     "[--height H] [--fps F] [--seconds S] [--bitrate kbps] "
                     "[--gop N] [--rtp] [--convert] [--label L]\n");
        return 2;
    }

    const bool hevc = a.codec == "h265" || a.codec == "hevc";
    const char* encName = hevc ? "v4l2h265enc" : "v4l2h264enc";
    const char* parserName = hevc ? "h265parse" : "h264parse";
    const char* payName = hevc ? "rtph265pay" : "rtph264pay";
    const char* depayName = hevc ? "rtph265depay" : "rtph264depay";
    const char* decName = hevc ? "v4l2h265dec" : "v4l2h264dec";
    const char* encodingName = hevc ? "H265" : "H264";

    GstElement* pipeline = gst_pipeline_new("probe-encode");
    GstElement* src = make("appsrc");
    GstElement* enc = make(encName);
    GstElement* parser = make(parserName);
    GstElement* outSink = make("appsink", "out");
    GstElement* convert = a.convert ? make("videoconvert") : nullptr;
    GstElement* nv12Caps = a.convert ? make("capsfilter", "nv12caps") : nullptr;
    GstElement* tee = a.rtp ? make("tee") : nullptr;
    GstElement* tapQueue = a.rtp ? make("queue", "tap") : nullptr;
    GstElement* payQueue = a.rtp ? make("queue", "payq") : nullptr;
    GstElement* pay = a.rtp ? make(payName) : nullptr;
    GstElement* udpSink = a.rtp ? make("udpsink") : nullptr;
    GstElement* udpSrc = a.rtp ? make("udpsrc") : nullptr;
    GstElement* rtpCaps = a.rtp ? make("capsfilter", "rtpcaps") : nullptr;
    GstElement* depay = a.rtp ? make(depayName) : nullptr;
    GstElement* parser2 = a.rtp ? make(parserName, "p2") : nullptr;
    GstElement* dec = a.rtp ? make(decName) : nullptr;
    GstElement* decSink = a.rtp ? make("appsink", "dec") : nullptr;

    if (pipeline == nullptr || src == nullptr || enc == nullptr
        || parser == nullptr || outSink == nullptr
        || (a.convert && (convert == nullptr || nv12Caps == nullptr))
        || (a.rtp && (tee == nullptr || tapQueue == nullptr
                      || payQueue == nullptr || pay == nullptr
                      || udpSink == nullptr || udpSrc == nullptr
                      || rtpCaps == nullptr || depay == nullptr
                      || parser2 == nullptr || dec == nullptr
                      || decSink == nullptr))) {
        std::fprintf(stderr, "failed to create pipeline elements\n");
        return 1;
    }

    // Encoder input: NV12 (the only raw format /dev/video18 accepts) or
    // RGBx through videoconvert.
    const char* inFormat = a.convert ? "RGBx" : "NV12";
    GstCaps* inCaps;
    if (a.fps > 0) {
        inCaps = gst_caps_new_simple(
            "video/x-raw", "format", G_TYPE_STRING, inFormat, "width",
            G_TYPE_INT, a.width, "height", G_TYPE_INT, a.height, "framerate",
            GST_TYPE_FRACTION, int(a.fps * 1000), 1000, nullptr);
    } else {
        inCaps = gst_caps_new_simple(
            "video/x-raw", "format", G_TYPE_STRING, inFormat, "width",
            G_TYPE_INT, a.width, "height", G_TYPE_INT, a.height, nullptr);
    }
    g_object_set(src, "caps", inCaps, "format", GST_FORMAT_TIME, "is-live",
                 FALSE, "block", TRUE, "max-bytes", guint64(16) * 1024
                 * 1024, nullptr);
    gst_caps_unref(inCaps);

    // This gst-plugins-good build exposes no direct bitrate/gop properties;
    // the V4L2 controls go through the extra-controls structure (verified on
    // the board: `controls,video_bitrate=4000000,video_gop_size=60`).
    {
        GstStructure* ctrls = gst_structure_new(
            "controls", "video_bitrate", G_TYPE_INT, a.bitrateKbps * 1000,
            "video_peak_bitrate", G_TYPE_INT,
            a.cbr ? a.bitrateKbps * 1000 : a.bitrateKbps * 2000,
            "video_bitrate_mode", G_TYPE_INT, a.cbr ? 1 : 0, "video_gop_size",
            G_TYPE_INT, a.gop, nullptr);
        g_object_set(enc, "extra-controls", ctrls, nullptr);
        gst_structure_free(ctrls);
    }

    const char* outMedia = hevc ? "video/x-h265" : "video/x-h264";
    GstCaps* outCaps = gst_caps_new_simple(outMedia, nullptr);
    if (hevc)
        gst_caps_set_simple(outCaps, "stream-format", G_TYPE_STRING,
                            "byte-stream", "alignment", G_TYPE_STRING, "au",
                            nullptr);
    else
        gst_caps_set_simple(outCaps, "stream-format", G_TYPE_STRING,
                            "byte-stream", "alignment", G_TYPE_STRING, "au",
                            nullptr);
    g_object_set(outSink, "caps", outCaps, "sync", FALSE, "max-buffers", 16,
                 "drop", FALSE, nullptr);
    gst_caps_unref(outCaps);
    if (a.rtp)
        g_object_set(decSink, "sync", FALSE, "max-buffers", 16, "drop", FALSE,
                     nullptr);

    // --- encode branch ------------------------------------------------
    gst_bin_add_many(GST_BIN(pipeline), src, nullptr);
    if (a.convert) {
        GstCaps* nv12 = gst_caps_new_simple("video/x-raw", "format",
                                            G_TYPE_STRING, "NV12", nullptr);
        g_object_set(nv12Caps, "caps", nv12, nullptr);
        gst_caps_unref(nv12);
        gst_bin_add_many(GST_BIN(pipeline), convert, nv12Caps, enc, parser,
                         nullptr);
        if (!gst_element_link_many(src, convert, nv12Caps, enc, parser,
                                   nullptr)) {
            std::fprintf(stderr, "encode link failed\n");
            return 1;
        }
    } else {
        gst_bin_add_many(GST_BIN(pipeline), enc, parser, nullptr);
        if (!gst_element_link_many(src, enc, parser, nullptr)) {
            std::fprintf(stderr, "encode link failed\n");
            return 1;
        }
    }

    if (a.rtp) {
        GstCaps* caps = gst_caps_new_simple(
            "application/x-rtp", "media", G_TYPE_STRING, "video",
            "encoding-name", G_TYPE_STRING, encodingName, "payload", G_TYPE_INT,
            96, "clock-rate", G_TYPE_INT, 90000, nullptr);
        g_object_set(rtpCaps, "caps", caps, nullptr);
        gst_caps_unref(caps);
        GstCaps* rtpReadCaps = gst_caps_new_simple(
            "application/x-rtp", "media", G_TYPE_STRING, "video",
            "encoding-name", G_TYPE_STRING, encodingName, "payload", G_TYPE_INT,
            96, "clock-rate", G_TYPE_INT, 90000, nullptr);
        g_object_set(udpSink, "host", "127.0.0.1", "port", 50178, "sync",
                     FALSE, "async", FALSE, nullptr);
        g_object_set(udpSrc, "port", 50178, "caps", rtpReadCaps, nullptr);
        gst_caps_unref(rtpReadCaps);

        gst_bin_add_many(GST_BIN(pipeline), tee, tapQueue, payQueue, pay,
                         udpSink, udpSrc, rtpCaps, depay, parser2, dec,
                         decSink, outSink, nullptr);
        // parser -> tee; tee tap -> outSink (encode-side stats),
        // tee tap -> pay -> udp (the wire format the console receives).
        const auto teeConnect = [&](GstElement* downstream) {
            GstPad* teeSrc = gst_element_request_pad_simple(tee, "src_%u");
            GstPad* sinkPad = gst_element_get_static_pad(downstream, "sink");
            const GstPadLinkReturn r = gst_pad_link(teeSrc, sinkPad);
            gst_object_unref(teeSrc);
            gst_object_unref(sinkPad);
            return r == GST_PAD_LINK_OK;
        };
        if (!gst_element_link(parser, tee)
            || !teeConnect(tapQueue) || !teeConnect(payQueue)
            || !gst_element_link_many(tapQueue, outSink, nullptr)
            || !gst_element_link_many(payQueue, pay, udpSink, nullptr)
            || !gst_element_link_many(udpSrc, rtpCaps, depay, parser2, dec,
                                      decSink, nullptr)) {
            std::fprintf(stderr, "rtp link failed\n");
            return 1;
        }
    } else {
        gst_bin_add(GST_BIN(pipeline), outSink);
        if (!gst_element_link(parser, outSink)) {
            std::fprintf(stderr, "sink link failed\n");
            return 1;
        }
    }

    struct rusage ru0 = {};
    getrusage(RUSAGE_SELF, &ru0);
    const double startUs = wallUs();
    if (gst_element_set_state(pipeline, GST_STATE_PLAYING)
        == GST_STATE_CHANGE_FAILURE) {
        std::fprintf(stderr, "pipeline failed to start\n");
        return 1;
    }

    std::atomic<bool> producing{true};
    std::atomic<std::uint64_t> produced{0};
    const double stopAtUs = startUs + (a.seconds + 2.0) * 1e6;
    const int frameBytes = a.convert ? a.width * a.height * 4
                                     : a.width * a.height * 3 / 2;

    SinkStats encStats;
    SinkStats decStats;

    std::thread encDrain(drainSink, outSink, std::ref(encStats), startUs,
                         std::ref(producing), stopAtUs);
    std::thread decDrain;
    if (a.rtp)
        decDrain = std::thread(drainSink, decSink, std::ref(decStats), startUs,
                               std::ref(producing), stopAtUs);

    // Producer: exactly one frame per deadline slot (paced), or as fast as
    // the encoder accepts (free-run).
    GstBuffer* buf = nullptr;
    std::vector<std::uint8_t> frame(static_cast<std::size_t>(frameBytes));
    for (std::uint64_t i = 0;; ++i) {
        const double dueUs = startUs
            + (a.fps > 0 ? double(i) / a.fps : 0.0) * 1e6;
        while (a.fps > 0 && wallUs() < dueUs)
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        if (wallUs() - startUs > a.seconds * 1e6)
            break;

        if (a.convert)
            fillRgbx(frame, a.width, a.height, int(i));
        else
            fillNv12(frame, a.width, a.height, int(i));

        buf = gst_buffer_new_allocate(nullptr, gsize(frame.size()), nullptr);
        GstMapInfo map;
        gst_buffer_map(buf, &map, GST_MAP_WRITE);
        std::memcpy(map.data, frame.data(), frame.size());
        gst_buffer_unmap(buf, &map);
        GST_BUFFER_PTS(buf) = GstClockTime(g_get_monotonic_time() * 1000);
        if (a.fps > 0)
            GST_BUFFER_DURATION(buf) =
                GstClockTime(std::uint64_t(1e9 / a.fps));
        const GstFlowReturn ret =
            gst_app_src_push_buffer(GST_APP_SRC(src), buf);
        ++produced;
        if (ret != GST_FLOW_OK)
            break;
    }
    gst_app_src_end_of_stream(GST_APP_SRC(src));
    producing.store(false);

    encDrain.join();
    if (decDrain.joinable())
        decDrain.join();

    struct rusage ru1 = {};
    getrusage(RUSAGE_SELF, &ru1);
    gst_element_set_state(pipeline, GST_STATE_NULL);

    // Steady-state window: from the first encoded buffer (skips the encoder
    // start-up) to the end. Using the raw window would understate fps.
    const double wallMs = (wallUs() - startUs) / 1000.0;
    const double steadyMs = std::max(1.0, wallMs - std::max(0.0, encStats.firstOutMs));
    const double fpsOut =
        double(encStats.frames) / (steadyMs / 1000.0);
    const double kbps = double(encStats.bytes) * 8.0 / steadyMs;

    std::printf(
        "RESULT label=%s codec=%s size=%dx%d paced=%.0f produced=%llu "
        "encoded=%llu fps=%.2f bitrate=%.0fkbps cpu=%.1f%% rss=%ldMB "
        "firstOutMs=%.1f",
        a.label.c_str(), a.codec.c_str(), a.width, a.height, a.fps,
        (unsigned long long)produced.load(),
        (unsigned long long)encStats.frames, fpsOut, kbps,
        cpuPctSince(ru0, ru1, wallMs), rssMb(ru1), encStats.firstOutMs);
    printLatencies("enc", encStats.latMs);
    if (a.rtp) {
        const double decFps =
            wallMs > 0 ? double(decStats.frames) / (wallMs / 1000.0) : 0.0;
        std::printf(" decoded=%llu decFps=%.2f",
                    (unsigned long long)decStats.frames, decFps);
        printLatencies("e2e", decStats.latMs);
    }
    std::printf("\n");
    return 0;
}
