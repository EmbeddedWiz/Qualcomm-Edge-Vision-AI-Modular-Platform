#include "broadcast/VenusH265Encoder.h"

#include "broadcast/BroadcastConfig.h"
#include "broadcast/RgbToNv12.h"

#include <QImage>

#include <atomic>
#include <chrono>
#include <vector>

#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <gst/video/video-event.h>

namespace evision::broadcast {

struct VenusH265Encoder::Impl {
    GstElement* pipeline = nullptr;
    GstElement* appsrc = nullptr;
    GstElement* encoder = nullptr;
    GstPad* encSrcPad = nullptr;
    int forceKeyEvery = 0;
    guint framesPushed = 0;
    guint keyCount = 0;
    int width = 0;
    int height = 0;
    int fps = 0;
    GstClockTime pts = 0;
    std::chrono::steady_clock::time_point started;
    std::atomic<bool> running{false};
    std::atomic<quint64> framesIn{0};
    std::atomic<quint64> framesOut{0};
    std::atomic<quint64> bytesOut{0};

    static GstPadProbeReturn onParserBuffer(GstPad*, GstPadProbeInfo* info,
                                            gpointer user)
    {
        auto* self = static_cast<Impl*>(user);
        GstBuffer* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
        if (buffer != nullptr) {
            self->framesOut.fetch_add(1, std::memory_order_relaxed);
            self->bytesOut.fetch_add(
                quint64(gst_buffer_get_size(buffer)),
                std::memory_order_relaxed);
        }
        return GST_PAD_PROBE_OK;
    }
};

VenusH265Encoder::VenusH265Encoder() : m_impl(std::make_unique<Impl>()) {}

VenusH265Encoder::~VenusH265Encoder() = default;

bool VenusH265Encoder::start(const Config& config, int width, int height,
                             QString* error)
{
    if (m_impl->running.load())
        return false;
    if (!nv12SupportedSize(width, height)) {
        if (error)
            *error = QStringLiteral("broadcast: %1x%2 is not an NV12 size")
                         .arg(width)
                         .arg(height);
        return false;
    }
    if (config.fps < 1 || config.fps > 240) {
        if (error)
            *error = QStringLiteral("broadcast: fps %1 out of range 1..240")
                         .arg(config.fps);
        return false;
    }

    // gst_init is idempotent; the rest of the app also lazy-inits GStreamer.
    gst_init(nullptr, nullptr);

    Impl& d = *m_impl;
    d.width = width;
    d.height = height;
    d.fps = config.fps;
    d.pts = 0;
    d.framesPushed = 0;
    d.keyCount = 0;
    // IDR every 2 seconds for late joiners (see pushRgb32).
    d.forceKeyEvery = config.fps * 2;
    d.framesIn.store(0);
    d.framesOut.store(0);
    d.bytesOut.store(0);
    d.started = std::chrono::steady_clock::now();

    d.pipeline = gst_pipeline_new("evision-broadcast");
    GstElement* src = gst_element_factory_make("appsrc", "src");
    GstElement* enc = gst_element_factory_make("v4l2h265enc", nullptr);
    GstElement* parser = gst_element_factory_make("h265parse", nullptr);
    GstElement* pay = gst_element_factory_make("rtph265pay", nullptr);
    GstElement* sink = gst_element_factory_make("udpsink", nullptr);
    if (d.pipeline == nullptr || src == nullptr || enc == nullptr
        || parser == nullptr || pay == nullptr || sink == nullptr) {
        if (error)
            *error = QStringLiteral(
                "broadcast: GStreamer elements missing (v4l2h265enc / "
                "h265parse / rtph265pay / udpsink)");
        if (d.pipeline != nullptr) {
            gst_object_unref(d.pipeline);
            d.pipeline = nullptr;
        }
        return false;
    }
    d.appsrc = src;
    d.encoder = enc;

    // Encoder input caps. framerate, interlace-mode and colorimetry are
    // all mandatory on this build (F7): without framerate the Venus
    // encoder accepts the caps and never dequeues a buffer.
    GstCaps* caps = gst_caps_new_simple(
        "video/x-raw", "format", G_TYPE_STRING, "NV12", "width", G_TYPE_INT,
        width, "height", G_TYPE_INT, height, "framerate", GST_TYPE_FRACTION,
        config.fps, 1, "interlace-mode", G_TYPE_STRING, "progressive",
        "colorimetry", G_TYPE_STRING, "bt601", nullptr);
    // block=TRUE + max-bytes bounds the queue and throttles the producer
    // to the encoder (F8: block=FALSE ignores the limits entirely).
    g_object_set(src, "caps", caps, "format", GST_FORMAT_TIME, "is-live", TRUE,
                 "block", TRUE, "max-bytes", guint64(16) * 1024 * 1024,
                 nullptr);
    gst_caps_unref(caps);

    // Bitrate/gop through the V4L2 extra-controls structure (the gst
    // element exposes no direct properties; same call as probe_encode).
    {
        GstStructure* ctrls = gst_structure_new(
            "controls", "video_bitrate", G_TYPE_INT, config.bitrateKbps * 1000,
            "video_peak_bitrate", G_TYPE_INT,
            config.cbr ? config.bitrateKbps * 1000 : config.peakKbps * 1000,
            "video_bitrate_mode", G_TYPE_INT, config.cbr ? 1 : 0,
            "video_gop_size", G_TYPE_INT, config.gop, nullptr);
        g_object_set(enc, "extra-controls", ctrls, nullptr);
        gst_structure_free(ctrls);
    }

    // config-interval is a seconds interval, not "before every keyframe":
    // 1 = repeat VPS/SPS/PPS once per second. The parameter sets are tiny
    // compared to the payload, so a late joiner gets them within 1 s.
    g_object_set(pay, "pt", 96, "config-interval", 1, nullptr);
    g_object_set(sink, "host", config.host.toUtf8().constData(), "port",
                 guint(config.port), "sync", FALSE, "async", FALSE, nullptr);

    gst_bin_add_many(GST_BIN(d.pipeline), src, enc, parser, pay, sink, nullptr);
    if (!gst_element_link_many(src, enc, parser, pay, sink, nullptr)) {
        if (error)
            *error = QStringLiteral("broadcast: pipeline link failed");
        gst_object_unref(d.pipeline);
        d.pipeline = nullptr;
        return false;
    }

    // Cached src pad of the encoder for upstream force-key-unit events.
    // The pad ref and the pipeline are intentionally leaked together (F5).
    d.encSrcPad = gst_element_get_static_pad(enc, "src");

    // Count encoded output at the parser: frames and bytes for the stats
    // line (bitrate). Runs on a GStreamer streaming thread; atomics only.
    GstPad* parserSrc = gst_element_get_static_pad(parser, "src");
    if (parserSrc != nullptr) {
        gst_pad_add_probe(parserSrc, GST_PAD_PROBE_TYPE_BUFFER,
                          &Impl::onParserBuffer, &d, nullptr);
        gst_object_unref(parserSrc);
    }

    if (gst_element_set_state(d.pipeline, GST_STATE_PLAYING)
        == GST_STATE_CHANGE_FAILURE) {
        if (error)
            *error = QStringLiteral("broadcast: PLAYING state change failed");
        // Deliberately do not touch the state again (F5): drop the
        // reference only after a failed transition, where no stream ran.
        gst_object_unref(d.pipeline);
        d.pipeline = nullptr;
        return false;
    }

    // Surface a device-open failure (e.g. /dev/video18 busy) instead of
    // failing silently on the first push.
    GstBus* bus = gst_element_get_bus(d.pipeline);
    GstMessage* msg = gst_bus_timed_pop_filtered(
        bus, 500 * GST_MSECOND, GstMessageType(GST_MESSAGE_ERROR));
    gst_object_unref(bus);
    if (msg != nullptr) {
        GError* gerr = nullptr;
        gchar* debug = nullptr;
        gst_message_parse_error(msg, &gerr, &debug);
        if (error) {
            *error = QStringLiteral("broadcast: %1")
                         .arg(QString::fromUtf8(
                             gerr != nullptr ? gerr->message : "PIPELINE"));
        }
        g_clear_error(&gerr);
        g_free(debug);
        gst_message_unref(msg);
        // Park instead of NULL (F5); the pipeline is left for process exit.
        gst_element_set_state(d.pipeline, GST_STATE_PAUSED);
        return false;
    }

    d.running.store(true);
    return true;
}

void VenusH265Encoder::stop()
{
    Impl& d = *m_impl;
    if (!d.running.exchange(false))
        return;
    if (d.pipeline == nullptr)
        return;

    // End of stream, let the encoder flush its last frames, then PARK in
    // PAUSED. Never set NULL: streamoff under load can hang for minutes
    // (F5) and this is the app's exit path. The pipeline is intentionally
    // leaked; Stage 1 starts one pipeline per process.
    if (d.appsrc != nullptr)
        gst_app_src_end_of_stream(GST_APP_SRC(d.appsrc));
    GstBus* bus = gst_element_get_bus(d.pipeline);
    GstMessage* msg = gst_bus_timed_pop_filtered(
        bus, 300 * GST_MSECOND,
        GstMessageType(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
    if (msg != nullptr)
        gst_message_unref(msg);
    gst_object_unref(bus);
    gst_element_set_state(d.pipeline, GST_STATE_PAUSED);
    d.appsrc = nullptr;
    d.pipeline = nullptr;
}

bool VenusH265Encoder::isRunning() const
{
    return m_impl->running.load();
}

bool VenusH265Encoder::pushRgb32(const QImage& image)
{
    Impl& d = *m_impl;
    if (!d.running.load() || d.pipeline == nullptr)
        return false;
    if (image.isNull() || image.width() != d.width || image.height() != d.height)
        return false;

    QImage frame = image;
    if (frame.format() != QImage::Format_RGB32
        && frame.format() != QImage::Format_ARGB32)
        frame = frame.convertToFormat(QImage::Format_RGB32);
    if (frame.isNull())
        return false;

    // Venus emits an IDR only for the very first frame; video_gop_size
    // yields non-IDR I-frames, so a late joiner can never start decoding
    // (F9). Ask the encoder for a real IDR through the standard upstream
    // force-key-unit event every 2 s. gst_pad_send_event unrefs the event.
    if (d.encSrcPad != nullptr && d.forceKeyEvery > 0
        && ++d.framesPushed >= guint(d.forceKeyEvery)) {
        d.framesPushed = 0;
        GstEvent* ev = gst_video_event_new_upstream_force_key_unit(
            GST_CLOCK_TIME_NONE, TRUE, ++d.keyCount);
        if (!gst_pad_send_event(d.encSrcPad, ev))
            GST_WARNING("broadcast: force-key-unit not handled by encoder");
    }

    const std::size_t size = nv12Size(d.width, d.height);
    GstBuffer* buffer = gst_buffer_new_allocate(nullptr, size, nullptr);
    if (buffer == nullptr)
        return false;
    GstMapInfo map;
    if (!gst_buffer_map(buffer, &map, GST_MAP_WRITE)) {
        gst_buffer_unref(buffer);
        return false;
    }
    if (!rgb32ToNv12(frame.constBits(), frame.bytesPerLine(), d.width,
                     d.height, map.data)) {
        gst_buffer_unmap(buffer, &map);
        gst_buffer_unref(buffer);
        return false;
    }
    gst_buffer_unmap(buffer, &map);

    GST_BUFFER_PTS(buffer) = d.pts;
    GST_BUFFER_DURATION(buffer) = GST_SECOND / GstClockTime(d.fps);
    d.pts += GST_SECOND / GstClockTime(d.fps);
    d.framesIn.fetch_add(1, std::memory_order_relaxed);

    // Takes ownership of the buffer. With block=TRUE this waits while the
    // appsrc queue is full; the caller is the broadcast worker, never the
    // GUI thread.
    const GstFlowReturn rc =
        gst_app_src_push_buffer(GST_APP_SRC(d.appsrc), buffer);
    return rc == GST_FLOW_OK;
}

VenusH265Encoder::Stats VenusH265Encoder::stats() const
{
    const Impl& d = *m_impl;
    Stats s;
    s.framesIn = d.framesIn.load(std::memory_order_relaxed);
    s.framesOut = d.framesOut.load(std::memory_order_relaxed);
    s.bytesOut = d.bytesOut.load(std::memory_order_relaxed);
    s.elapsedSec = std::chrono::duration<double>(std::chrono::steady_clock::now()
                                                 - d.started)
                       .count();
    return s;
}

} // namespace evision::broadcast
