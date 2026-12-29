// One-off decode benchmark probe (project tree, not shipped; not a ctest).
// Measures SW H.264 / HW H.265 throughput and frame-drop analysis for
// files, then the same shape for the live path.
//
// Build (board; GStreamer dev headers present):
//   g++ -O2 -std=c++17 -pthread -DEVISION_GST_HAVE_HEADERS=1 \
//       -I../framework/src probe_decode.cpp -o probe_decode \
//       $(pkg-config --cflags --libs gstreamer-1.0 gstreamer-app-1.0 \
//         gstreamer-video-1.0)
//
// Usage:
//   probe_decode --file clip.mkv --dec v4l2h265dec [--sync] [--convert]
//                [--prod] [--seconds 8] [--label hw265]
//
//   throughput run  (default): decodes as fast as possible, no drop
//   production run  (--prod): max-buffers=1 + drop, the GUI sink exactly
//   paced run       (--sync): sink follows the stream clock (30 fps here)
//
// Measures decode-only (and optionally production conversion) throughput:
// frames pulled per wall second, time to first frame, process CPU time
// (all threads), peak RSS. --sync runs the sink at the stream's pace (the
// production file path), without it the pipeline decodes as fast as the
// hardware allows (the headroom number). --convert applies the exact
// production yuv::convertImageParallel geometry (GstYuvPlanes.h) so the
// probe's convert cost is comparable to the GUI pipeline.
//
// --copy: copies the mapped planes into ordinary cached heap
// first, times the copy, and converts from there. Venus NV12 is DMA-BUF
// mmap; if converting from the copy is ~as fast as from avdec I420 while
// converting in place is 3.4x slower, the memory mapping is the cause.
#include <gst/app/gstappsink.h>
#include <gst/gst.h>

#include <sys/resource.h>

#include <limits.h>
#include <stdlib.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "video/GstYuvPlanes.h"

namespace {

// Two sink policies, both needed:
//  - default (throughput): unlimited queue, no drop -> frames = every frame
//    the decoder produced, fps = the pipeline's real capability.
//  - --prod (production): max-buffers=1, drop=true, the GstVideoFileSource
//    appsink exactly; frames = frames the GUI would actually show, so
//    decoded-vs-shown gap at real pace is visible (mostly with --sync,
//    where the deadline is the stream's own 30 fps).
struct Args {
    std::string file;
    std::string dec;
    std::string label;
    double seconds = 8.0;
    bool sync = false;
    bool convert = false;
    bool prod = false;
    bool copy = false;
    bool copy2 = false;
};

bool parseArgs(int argc, char** argv, Args& a)
{
    for (int i = 1; i < argc; ++i) {
        const std::string k = argv[i];
        const auto next = [&]() -> const char* {
            return i + 1 < argc ? argv[++i] : nullptr;
        };
        if (k == "--file") {
            const char* v = next();
            if (!v) return false;
            a.file = v;
        } else if (k == "--dec") {
            const char* v = next();
            if (!v) return false;
            a.dec = v;
        } else if (k == "--label") {
            const char* v = next();
            if (!v) return false;
            a.label = v;
        } else if (k == "--seconds") {
            const char* v = next();
            if (!v) return false;
            a.seconds = std::atof(v);
        } else if (k == "--sync") {
            a.sync = true;
        } else if (k == "--convert") {
            a.convert = true;
        } else if (k == "--prod") {
            a.prod = true;
        } else if (k == "--copy") {
            a.copy = true;
        } else if (k == "--copy2") {
            a.copy2 = true;
        } else {
            return false;
        }
    }
    if (a.label.empty())
        a.label = a.dec;
    return !a.file.empty() && !a.dec.empty();
}

// --copy uses the PRODUCTION helper (gstYuvCopyToCached, GstYuvPlanes.h),
// so the bench and the GUI share one implementation.

double cpuSeconds()
{
    rusage ru{};
    if (getrusage(RUSAGE_SELF, &ru) != 0)
        return 0.0;
    return double(ru.ru_utime.tv_sec + ru.ru_stime.tv_sec)
           + double(ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) / 1e6;
}

long peakRssKb()
{
    FILE* f = std::fopen("/proc/self/status", "r");
    if (!f)
        return -1;
    char line[256];
    long kb = -1;
    while (std::fgets(line, sizeof line, f)) {
        if (std::sscanf(line, "VmHWM: %ld kB", &kb) == 1)
            break;
    }
    std::fclose(f);
    return kb;
}

// g_filename_to_uri only accepts absolute paths: with a relative one it
// returns NULL and uridecodebin gets an empty uri, failing the PLAYING
// transition synchronously (it failed with "state-failed" on every run).
std::string uriFor(const std::string& path)
{
    char abs[4096];
    const std::string full = realpath(path.c_str(), abs) ? std::string(abs)
                                                         : path;
    gchar* uri = g_filename_to_uri(full.c_str(), nullptr, nullptr);
    std::string out = uri ? uri : "";
    g_free(uri);
    return out;
}

// Force one decoder the same way production does (applyDecoderRanks): the
// chosen element gets PRIMARY+10, every other candidate is demoted to NONE.
// uridecodebin then autoplugs exactly that decoder; a manual
// demux+parse+dec chain negotiates differently from the real pipeline
// (avdec_h264 + capsfilter = not-negotiated, while
// uridecodebin + the identical appsink caps works — the production path).
void forceDecoder(const std::string& chosen)
{
    const char* candidates[] = {"v4l2h264dec", "v4l2h265dec", "avdec_h264",
                                "avdec_h265"};
    for (const char* name : candidates) {
        GstElementFactory* factory = gst_element_factory_find(name);
        if (factory != nullptr) {
            gst_plugin_feature_set_rank(GST_PLUGIN_FEATURE(factory),
                                        chosen == name ? GST_RANK_PRIMARY + 10
                                                       : GST_RANK_NONE);
            gst_object_unref(factory);
        }
    }
}

// Drain and print bus diagnostics so a failed negotiation shows why.
void dumpBus(GstElement* pipeline, const char* label)
{
    GstBus* bus = gst_element_get_bus(pipeline);
    if (bus == nullptr)
        return;
    GstMessage* msg = nullptr;
    while ((msg = gst_bus_pop(bus)) != nullptr) {
        if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError* err = nullptr;
            gchar* dbg = nullptr;
            gst_message_parse_error(msg, &err, &dbg);
            std::fprintf(stderr, "BUS,label=%s,error=%s,debug=%s\n", label,
                         err ? err->message : "?", dbg ? dbg : "");
            if (err) g_error_free(err);
            g_free(dbg);
        } else if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS) {
            std::fprintf(stderr, "BUS,label=%s,eos\n", label);
        }
        gst_message_unref(msg);
    }
    gst_object_unref(bus);
}

// uridecodebin autoplugs demux/parse/decode and exposes raw video pads:
// link the first video pad to the appsink (audio pads stay unlinked).
void onDecodebinPad(GstElement*, GstPad* pad, gpointer sink)
{
    GstCaps* caps = gst_pad_query_caps(pad, nullptr);
    bool video = false;
    if (caps != nullptr && gst_caps_get_size(caps) > 0) {
        const char* name =
            gst_structure_get_name(gst_caps_get_structure(caps, 0));
        video = name != nullptr && g_str_has_prefix(name, "video/");
    }
    if (caps != nullptr)
        gst_caps_unref(caps);
    if (!video)
        return;
    GstPad* sinkPad = gst_element_get_static_pad(GST_ELEMENT(sink), "sink");
    if (sinkPad != nullptr) {
        gst_pad_link(pad, sinkPad);
        gst_object_unref(sinkPad);
    }
}

} // namespace

int main(int argc, char** argv)
{
    Args args;
    if (!parseArgs(argc, argv, args)) {
        std::fprintf(stderr,
                     "usage: probe_decode --file F --dec ELEMENT [--sync] "
                     "[--convert] [--copy] [--prod] [--seconds N] [--label L]\n");
        return 2;
    }
    gst_init(nullptr, nullptr);

    forceDecoder(args.dec);

    GstElement* pipeline = gst_pipeline_new("probe-decode");
    GstElement* dec = gst_element_factory_make("uridecodebin", "dec");
    GstElement* sink = gst_element_factory_make("appsink", "sink");
    if (!pipeline || !dec || !sink) {
        std::fprintf(stderr, "RESULT,label=%s,error=element-missing\n",
                     args.label.c_str());
        return 3;
    }
    const std::string uri = uriFor(args.file);
    if (uri.empty() || uri.rfind("file:", 0) != 0) {
        std::fprintf(stderr, "RESULT,label=%s,error=bad-uri,file=%s\n",
                     args.label.c_str(), args.file.c_str());
        return 3;
    }
    g_object_set(dec, "uri", uri.c_str(), nullptr);
    g_object_set(sink,
                 "emit-signals", FALSE,
                 "sync", args.sync ? TRUE : FALSE,
                 "max-buffers", args.prod ? 1u : 0u,
                 "drop", args.prod ? TRUE : FALSE,
                 nullptr);
    GstCaps* caps = gst_caps_from_string("video/x-raw, format=(string){NV12, I420}");
    g_object_set(sink, "caps", caps, nullptr);
    gst_caps_unref(caps);

    gst_bin_add_many(GST_BIN(pipeline), dec, sink, nullptr);
    g_signal_connect(dec, "pad-added", G_CALLBACK(onDecodebinPad), sink);

    const double cpu0 = cpuSeconds();
    const auto tOpen = std::chrono::steady_clock::now();
    if (gst_element_set_state(pipeline, GST_STATE_PLAYING)
        == GST_STATE_CHANGE_FAILURE) {
        std::fprintf(stderr, "RESULT,label=%s,error=state-failed,uri=%s\n",
                     args.label.c_str(), uri.c_str());
        dumpBus(pipeline, args.label.c_str());
        gst_object_unref(pipeline);
        return 3;
    }

    // First sample: the time-to-first-frame number the live path cares about.
    GstSample* first = gst_app_sink_try_pull_sample(GST_APP_SINK(sink),
                                                    15 * GST_SECOND);
    const double firstMs = std::chrono::duration<double, std::milli>(
                               std::chrono::steady_clock::now() - tOpen)
                               .count();
    if (!first) {
        std::fprintf(stderr, "RESULT,label=%s,error=no-first-frame,firstMs=%.0f\n",
                     args.label.c_str(), firstMs);
        dumpBus(pipeline, args.label.c_str());
        gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_object_unref(pipeline);
        return 3;
    }

    const GstCaps* fcaps = gst_sample_get_caps(first);
    const GstStructure* st =
        fcaps ? gst_caps_get_structure(fcaps, 0) : nullptr;
    const char* format = st ? gst_structure_get_string(st, "format") : "?";
    int width = 0;
    int height = 0;
    if (st) {
        gst_structure_get_int(st, "width", &width);
        gst_structure_get_int(st, "height", &height);
    }
    // Memory provenance: the same NV12 can arrive in cached system
    // memory or in a DMA-BUF mapping whose reads are 4.5-15x slower.
    const char* memName = "?";
    if (GstBuffer* fb = gst_sample_get_buffer(first)) {
        if (GstMemory* fmem = gst_buffer_peek_memory(fb, 0)) {
            if (fmem->allocator != nullptr)
                memName = GST_OBJECT_NAME(fmem->allocator);
        }
    }

    std::vector<std::uint32_t> rgb;
    if (args.convert && width > 0 && height > 0)
        rgb.resize(std::size_t(width) * std::size_t(height));
    // Cached-heap twin of the mapped planes (--copy): same strides, so the
    // converter walks identical geometry and only the memory type differs.
    std::vector<std::uint8_t> copyBuf;
    // Second scratch of the same size: a repeat read of the SAME mapping
    // right after the first separates "uncached pages" (second read equally
    // slow) from "cold lines" (second read fast). The file path shows
    // 1.1 ms unpaced but 10.9 ms paced, same buffer, same geometry.
    std::vector<std::uint8_t> copyBuf2;

    long frames = 0;
    long converted = 0;
    long long convertUs = 0;
    long long copyUs = 0;
    long long copy2Us = 0;
    long copies = 0;
    const auto tStart = std::chrono::steady_clock::now();
    const auto deadline =
        tStart + std::chrono::milliseconds(int(args.seconds * 1000.0));

    GstSample* sample = first;
    while (sample != nullptr) {
        if (args.convert && !rgb.empty()) {
            GstBuffer* buffer = gst_sample_get_buffer(sample);
            GstMapInfo map;
            if (buffer && gst_buffer_map(buffer, &map, GST_MAP_READ)) {
                evision::video::GstYuvInfo info =
                    evision::video::gstYuvInfo(fcaps, buffer, map, width,
                                               height);
                if (info.supported) {
                    info.view.out = rgb.data();
                    info.view.outStridePx = width;
                    evision::yuv::View view = info.view;
                    if (args.copy) {
                        const auto k0 = std::chrono::steady_clock::now();
                        view = evision::video::gstYuvCopyToCached(info.view,
                                                                  copyBuf);
                        copyUs += std::chrono::duration_cast<
                                      std::chrono::microseconds>(
                                      std::chrono::steady_clock::now() - k0)
                                      .count();
                        ++copies;
                        if (args.copy2) {
                            const auto k1 = std::chrono::steady_clock::now();
                            evision::video::gstYuvCopyToCached(info.view,
                                                               copyBuf2);
                            copy2Us += std::chrono::duration_cast<
                                           std::chrono::microseconds>(
                                           std::chrono::steady_clock::now()
                                           - k1)
                                           .count();
                        }
                    }
                    const auto c0 = std::chrono::steady_clock::now();
                    evision::yuv::convertImageParallel(view,
                                                       info.colorSpace);
                    convertUs += std::chrono::duration_cast<
                                     std::chrono::microseconds>(
                                     std::chrono::steady_clock::now() - c0)
                                     .count();
                    ++converted;
                }
                gst_buffer_unmap(buffer, &map);
            }
        }
        gst_sample_unref(sample);
        ++frames;
        if (std::chrono::steady_clock::now() >= deadline)
            break;
        // 100 ms is the app's pull timeout; a live/variable-rate source may
        // legitimately return null and the loop must not count it as EOS.
        sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink),
                                              100 * GST_MSECOND);
        if (gst_app_sink_is_eos(GST_APP_SINK(sink)))
            break;
    }

    const double wall = std::chrono::duration<double>(
                            std::chrono::steady_clock::now() - tStart)
                            .count();
    const double cpu = cpuSeconds() - cpu0;
    const long rss = peakRssKb();
    const double fps = wall > 0.0 ? double(frames) / wall : 0.0;
    const double cpuPct = wall > 0.0 ? 100.0 * cpu / wall : 0.0;
    const double convUs = converted > 0 ? double(convertUs) / converted : 0.0;
    const double cpUs = copies > 0 ? double(copyUs) / copies : 0.0;
    const double cp2Us = copies > 0 ? double(copy2Us) / copies : 0.0;

    std::printf("RESULT,label=%s,file=%s,dec=%s,format=%s,mem=%s,w=%d,h=%d,"
                "sync=%d,prod=%d,copy=%d,firstMs=%.0f,frames=%ld,wallS=%.2f,"
                "fps=%.2f,cpuPct=%.1f,peakRssKb=%ld,converted=%ld,"
                "convertUs=%.0f,copyUs=%.0f,copy2Us=%.0f\n",
                args.label.c_str(), args.file.c_str(), args.dec.c_str(),
                format, memName, width, height, args.sync ? 1 : 0,
                args.prod ? 1 : 0, args.copy ? 1 : 0, firstMs, frames, wall,
                fps, cpuPct, rss, converted, convUs, cpUs, cp2Us);

    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pipeline);
    return frames > 1 ? 0 : 4;
}
