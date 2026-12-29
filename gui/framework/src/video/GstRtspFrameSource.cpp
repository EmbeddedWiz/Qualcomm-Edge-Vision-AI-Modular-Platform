#include "video/GstRtspFrameSource.h"

#ifdef EVISION_HAS_GSTREAMER

#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <gst/video/video.h>

#include "video/BigCoreAffinity.h"
#include "video/GstDecodePref.h"
#include "video/GstYuvPlanes.h"
#include "video/YuvConvert.h"

#include <QDebug>

#include <chrono>

namespace evision {
namespace {

// rtspsrc pads are dynamic: link every source pad into decodebin and let
// capsfilter downstream decide what is usable (audio pads die there).
void onRtspPadAdded(GstElement*, GstPad* pad, gpointer data)
{
    GstElement* decodebin = GST_ELEMENT(data);
    GstPad* sinkPad = gst_element_get_static_pad(decodebin, "sink");
    if (sinkPad == nullptr)
        return;
    if (gst_pad_link(pad, sinkPad) != GST_PAD_LINK_OK)
        qWarning("GstRtspFrameSource: rtspsrc pad not linked to decodebin");
    gst_object_unref(sinkPad);
}

struct DecodeLinkCtx {
    GstElement* sink;   // appsink: takes the decoded 4:2:0 frames as-is
    bool linked;
};

// decodebin pads are dynamic too; take the FIRST video pad only (one
// camera stream per source by design).
void onDecodePadAdded(GstElement*, GstPad* pad, gpointer data)
{
    auto* ctx = static_cast<DecodeLinkCtx*>(data);
    if (ctx->linked)
        return;
    GstCaps* padCaps = gst_pad_query_caps(pad, nullptr);
    if (padCaps == nullptr)
        return;
    bool video = false;
    const guint n = gst_caps_get_size(padCaps);
    for (guint i = 0; i < n && !video; ++i) {
        const gchar* name = gst_structure_get_name(gst_caps_get_structure(padCaps, i));
        video = name != nullptr && g_str_has_prefix(name, "video/");
    }
    gst_caps_unref(padCaps);
    if (!video)
        return;
    GstPad* sinkPad = gst_element_get_static_pad(ctx->sink, "sink");
    if (sinkPad == nullptr)
        return;
    if (gst_pad_link(pad, sinkPad) == GST_PAD_LINK_OK)
        ctx->linked = true;
    gst_object_unref(sinkPad);
}

} // namespace

GstRtspFrameSource::GstRtspFrameSource(QObject* parent)
    : FrameSource(parent)
{
}

GstRtspFrameSource::~GstRtspFrameSource()
{
    close();
}

bool GstRtspFrameSource::open(const QString& spec)
{
    if (!spec.isEmpty())
        m_spec = spec;
    if (m_spec.isEmpty())
        return false;
    if (m_open.load())
        return true;

    // A previous worker may have exited on its own (EOS/error): reap it
    // before starting a new one.
    m_stop.store(false);
    if (m_thread.joinable())
        m_thread.join();

    {
        QMutexLocker lock(&m_mutex);
        m_latest = QImage();
        m_latestCaptureMs = 0;
        m_seq = 0;
        m_deliveredSeq = 0;
        m_size = QSize();
        m_error.clear();
    }
    m_open.store(true);
    m_thread = std::thread(&GstRtspFrameSource::workerLoop, this);
    return true;
}

void GstRtspFrameSource::close()
{
    m_stop.store(true);
    if (m_thread.joinable())
        m_thread.join();
    m_open.store(false);
}

void GstRtspFrameSource::setCredentials(const QString& user, const QString& password)
{
    m_user = user;
    m_password = password;
}

QSize GstRtspFrameSource::videoSize() const
{
    QMutexLocker lock(&m_mutex);
    return m_size;
}

QString GstRtspFrameSource::lastError() const
{
    QMutexLocker lock(&m_mutex);
    return m_error;
}

void GstRtspFrameSource::reportError(const QString& text)
{
    {
        QMutexLocker lock(&m_mutex);
        m_error = text;
    }
    emit streamError(text);
}

void GstRtspFrameSource::publishFrame(const QImage& image, qint64 arrivalMs)
{
    bool sizeChanged = false;
    QSize newSize;
    {
        QMutexLocker lock(&m_mutex);
        m_latest = image;
        m_latestCaptureMs = arrivalMs;
        ++m_seq;
        if (m_size != image.size()) {
            m_size = image.size();
            newSize = m_size;
            sizeChanged = true;
        }
    }
    if (sizeChanged)
        emit videoSizeChanged(newSize);
}

Frame GstRtspFrameSource::grabFrame()
{
    Frame f;
    QMutexLocker lock(&m_mutex);
    if (m_seq == m_deliveredSeq || m_latest.isNull())
        return f;
    m_deliveredSeq = m_seq;
    f.image = m_latest;
    f.valid = true;
    f.sequence = m_seq;
    f.timestampMs = m_latestCaptureMs;
    f.captureMs = m_latestCaptureMs;
    f.convertedMs = m_latestCaptureMs;
    f.deliveredMs = monoMsNow();
    return f;
}

// ------------------------------------------------------------------ //
// Worker: build, run, tear down the pipeline in one thread
// ------------------------------------------------------------------ //

void GstRtspFrameSource::workerLoop()
{
    if (!gst_is_initialized())
        gst_init(nullptr, nullptr);
    // Settings -> Video decode: V4L2 vs FFmpeg, re-applied per connection.
    video::applyDecoderRanks();
    // Venus NV12 lives in an uncached DMA-BUF mapping; little cores read
    // it 9x slower (see BigCoreAffinity.h).
    video::pinThreadToBigCores();

    const auto fail = [this](const QString& text) {
        reportError(text);
        m_open.store(false);
    };

    GstElement* pipeline = gst_pipeline_new("evision-rtsp");
    GstElement* src = gst_element_factory_make("rtspsrc", "src");
    GstElement* decode = gst_element_factory_make("decodebin", "dec");
    GstElement* appSink = gst_element_factory_make("appsink", "sink");

    const auto release = [&]() {
        if (pipeline != nullptr) {
            gst_element_set_state(pipeline, GST_STATE_NULL);
            gst_object_unref(pipeline);
            pipeline = nullptr;
        }
    };

    if (pipeline == nullptr || src == nullptr || decode == nullptr
        || appSink == nullptr) {
        release();
        fail(QStringLiteral("GStreamer RTSP: missing plugins (rtspsrc/decodebin/"
                            "appsink) — install gst-plugins-base."));
        return;
    }

    // The appsink takes the decoder's native 4:2:0 output (NV12 from the
    // V4L2 decoders, I420 from FFmpeg/jpegdec); the pull loop converts
    // with the NEON engine instead of videoconvert.
    g_object_set(appSink,
                 "emit-signals", FALSE,
                 "sync", FALSE,
                 "max-buffers", 1,
                 "drop", TRUE,
                 nullptr);

    g_object_set(src,
                 "location", m_spec.toUtf8().constData(),
                 "protocols", 4 /* GST_RTSP_LOWER_TRANS_TCP */,
                 "latency", guint(qMax(0, m_latencyMs)),
                 nullptr);
    if (!m_user.isEmpty())
        g_object_set(src, "user-id", m_user.toUtf8().constData(), nullptr);
    if (!m_password.isEmpty())
        g_object_set(src, "user-pw", m_password.toUtf8().constData(), nullptr);
    if (m_allowSelfSigned)
        g_object_set(src, "tls-validation-flags", 0, nullptr);

    gst_bin_add_many(GST_BIN(pipeline), src, decode, appSink, nullptr);

    // Dynamic pads: hook the two "pad-added" seams before PLAYING.
    g_signal_connect(src, "pad-added", G_CALLBACK(onRtspPadAdded), decode);
    DecodeLinkCtx linkCtx{appSink, false};
    g_signal_connect(decode, "pad-added", G_CALLBACK(onDecodePadAdded), &linkCtx);

    // The dynamic pads may arrive before or after PLAYING; both pad-added
    // handlers above run whenever the pads appear.
    if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        release();
        fail(QStringLiteral("GStreamer RTSP: could not start the pipeline."));
        return;
    }

    GstBus* bus = gst_element_get_bus(pipeline);
    GstAppSink* sink = GST_APP_SINK(appSink);
    QString terminalError;
    bool formatWarned = false;
    // Cached-heap twin of the Venus NV12 planes, see
    // GstYuvPlanes.h: in-place conversion from the DMA-BUF mapping is
    // ~4.5x slower per pixel than from cached heap.
    std::vector<std::uint8_t> yuvScratch;

    while (!m_stop.load()) {
        // 100 ms pull keeps the loop responsive to close()/stop.
        GstSample* sample = gst_app_sink_try_pull_sample(sink, 100 * GST_MSECOND);
        if (sample != nullptr) {
            GstCaps* sampleCaps = gst_sample_get_caps(sample);
            GstBuffer* buffer = gst_sample_get_buffer(sample);
            int width = 0;
            int height = 0;
            if (sampleCaps != nullptr && gst_caps_get_size(sampleCaps) > 0) {
                const GstStructure* st = gst_caps_get_structure(sampleCaps, 0);
                gst_structure_get_int(st, "width", &width);
                gst_structure_get_int(st, "height", &height);
            }
            if (sampleCaps != nullptr && buffer != nullptr && width > 0
                && height > 0) {
                GstMapInfo map;
                if (gst_buffer_map(buffer, &map, GST_MAP_READ)) {
                    const video::GstYuvInfo yuvInfo =
                        video::gstYuvInfo(sampleCaps, buffer, map, width,
                                          height);
                    if (yuvInfo.supported) {
                        QImage image(width, height, QImage::Format_RGB32);
                        if (!image.isNull()) {
                            yuv::View view = video::gstYuvNeedsCachedCopy(
                                                yuvInfo)
                                ? video::gstYuvCopyToCached(yuvInfo.view,
                                                            yuvScratch)
                                : yuvInfo.view;
                            view.out = reinterpret_cast<std::uint32_t*>(
                                image.bits());
                            view.outStridePx = int(image.bytesPerLine() / 4);
                            yuv::convertImageParallel(view,
                                                      yuvInfo.colorSpace);
                            publishFrame(image, monoMsNow());
                        }
                    } else if (!formatWarned) {
                        formatWarned = true;
                        qWarning("GstRtspFrameSource: unsupported pixel format %s",
                                 yuvInfo.format != nullptr
                                     ? yuvInfo.format
                                     : "(none)");
                    }
                    gst_buffer_unmap(buffer, &map);
                }
            }
            gst_sample_unref(sample);
        }

        if (gst_app_sink_is_eos(sink)) {
            emit endOfStream();
            break;
        }

        GstMessage* msg = gst_bus_timed_pop_filtered(
            bus, 0, GstMessageType(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
        if (msg != nullptr) {
            if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
                GError* err = nullptr;
                gchar* debug = nullptr;
                gst_message_parse_error(msg, &err, &debug);
                terminalError = QStringLiteral("GStreamer RTSP: %1")
                                    .arg(err != nullptr ? QString::fromUtf8(err->message)
                                                        : QStringLiteral("unknown error"));
                if (err != nullptr)
                    g_error_free(err);
                if (debug != nullptr)
                    g_free(debug);
            } else {
                emit endOfStream();
            }
            gst_message_unref(msg);
            if (!terminalError.isEmpty())
                break;
        }
    }

    gst_object_unref(bus);
    release();
    m_open.store(false);

    if (!terminalError.isEmpty())
        reportError(terminalError);
}

} // namespace evision

#endif // EVISION_HAS_GSTREAMER
