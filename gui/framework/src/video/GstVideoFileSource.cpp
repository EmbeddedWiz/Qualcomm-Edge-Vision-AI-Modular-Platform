#include "video/GstVideoFileSource.h"

#ifdef EVISION_HAS_GSTREAMER

#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <gst/video/video.h>

#include "video/BigCoreAffinity.h"
#include "video/GstDecodePref.h"
#include "video/GstYuvPlanes.h"
#include "video/YuvConvert.h"

#include <QDebug>
#include <QFileInfo>
#include <QMutexLocker>
#include <QTimer>
#include <QUrl>

#include <chrono>
#include <cstdio>

namespace {
// uridecodebin pads are dynamic. Link the first decoded video pad to the
// appsink; route audio pads to a fakesink: the board is headless and an
// unlinked, undecoded audio pad would block the demuxer, while playbin's
// old autoaudiosink would try ALSA/Pulse and could fail the pipeline.
void onFileDecodePadAdded(GstElement*, GstPad* pad, gpointer data)
{
    GstElement* pipeline = GST_ELEMENT(data);
    GstCaps* padCaps = gst_pad_query_caps(pad, nullptr);
    if (padCaps == nullptr)
        return;
    bool video = false;
    bool audio = false;
    const guint n = gst_caps_get_size(padCaps);
    for (guint i = 0; i < n && !video && !audio; ++i) {
        const gchar* name =
            gst_structure_get_name(gst_caps_get_structure(padCaps, i));
        video = name != nullptr && g_str_has_prefix(name, "video/");
        audio = name != nullptr && g_str_has_prefix(name, "audio/");
    }
    gst_caps_unref(padCaps);

    if (video) {
        GstElement* sink = gst_bin_get_by_name(GST_BIN(pipeline), "videosink");
        if (sink == nullptr)
            return;
        GstPad* sinkPad = gst_element_get_static_pad(sink, "sink");
        if (sinkPad != nullptr) {
            if (!gst_pad_is_linked(sinkPad)
                && gst_pad_link(pad, sinkPad) != GST_PAD_LINK_OK)
                qWarning("GstVideoFileSource: video pad not linked");
            gst_object_unref(sinkPad);
        }
        gst_object_unref(sink);
    } else if (audio) {
        GstElement* sink = gst_element_factory_make("fakesink", nullptr);
        if (sink == nullptr)
            return;
        g_object_set(sink, "sync", FALSE, nullptr);
        gst_bin_add(GST_BIN(pipeline), sink);
        GstPad* sinkPad = gst_element_get_static_pad(sink, "sink");
        if (sinkPad != nullptr) {
            gst_pad_link(pad, sinkPad);
            gst_object_unref(sinkPad);
        }
        gst_element_sync_state_with_parent(sink);
    }
}
} // namespace

namespace evision {

struct GstFileState {
    GstElement* pipeline = nullptr;
    GstElement* sink = nullptr;
    GstBus* bus = nullptr;
    std::thread thread;
    std::atomic<bool> stop{false};
    std::atomic<bool> eosSeen{false};
    // EOS parking without a seek: a flushing seek at end of stream wedges
    // inside the qcom V4L2 decoder's flush (gst_element_seek never returns,
    // GUI freeze). The worker instead tears the pipeline down
    // and idles; play()/seek() ask for a fresh pipeline (`rebuild`) that
    // starts from the beginning (or `pendingSeekMs`).
    std::atomic<bool> park{false};
    std::atomic<bool> rebuild{false};
    std::atomic<qint64> pendingSeekMs{-1};   // start position for the next build
    // Live-pipeline seek request, performed on the WORKER with a NON-flushing
    // ACCURATE seek: GST_SEEK_FLAG_FLUSH wedges gst_element_seek forever in
    // the qcom V4L2 decoder (both codecs, PLAYING and preroll).
    std::atomic<qint64> seekRequestMs{-1};
    // Transport intent for the NEXT build (PlaybackState values). A rebuild
    // after a paused seek must come up PAUSED, not resume playback; a fresh
    // build from Stopped plays. GUI writes, the worker reads at build end.
    std::atomic<int> wantState{0};
    // Guards ONLY the pipeline/sink/bus pointers. Blocking GStreamer calls
    // (sample pull, bus pop, state change, seek, query) take a ref'd
    // snapshot and run outside: holding this through them starved the GUI
    // timer to a freeze whenever the pull stopped returning frames (EOS,
    // pause, preroll) — "evision_demo is not responding".
    QMutex mutex;
    // Position/duration cache filled by the WORKER: a
    // gst_element_query on the GUI thread deadlocks the whole window if the
    // pipeline wedges (qcom V4L2 flush), which made the app look
    // unkillable. The GUI timer now only reads these atomics. -1 = unknown.
    std::atomic<qint64> posMs{-1};
    std::atomic<qint64> durMs{-1};
};

GstVideoFileSource::GstVideoFileSource(QObject* parent)
    : FrameSource(parent)
{
    m_gst = new GstFileState;
    m_pollTimer = new QTimer(this);
    m_pollTimer->setInterval(200);
    connect(m_pollTimer, &QTimer::timeout, this, &GstVideoFileSource::pollPosition);
}

GstVideoFileSource::~GstVideoFileSource()
{
    close();
    delete m_gst;
}

QSize GstVideoFileSource::videoSize() const
{
    QMutexLocker lock(&m_mutex);
    return m_latest.size();
}

double GstVideoFileSource::frameDurationMs() const
{
    return m_frameRate > 0.0 ? 1000.0 / m_frameRate : 40.0;
}

void GstVideoFileSource::setError(const QString& text)
{
    m_error = text;
    emit playbackError(text);
}

void GstVideoFileSource::setState(PlaybackState s)
{
    if (m_state == s)
        return;
    m_state = s;
    emit stateChanged(int(s));
}

bool GstVideoFileSource::open(const QString& spec)
{
    const QString want = spec.trimmed().isEmpty() ? m_path : spec.trimmed();
    if (want.isEmpty()) {
        m_error = QStringLiteral("No video file selected.");
        return false;
    }
    const QFileInfo info(want);
    if (!info.exists() || !info.isFile()) {
        m_error = QStringLiteral("Video file not found: %1").arg(want);
        return false;
    }
    const QString absPath = info.absoluteFilePath();
    if (m_open && absPath == m_path)
        return true;

    close();
    m_path = absPath;
    m_error.clear();
    m_open = true;
    m_explicitStop = false;
    m_rateDirty = false;
    m_positionMs = 0;
    m_durationMs = 0;
    {
        QMutexLocker lock(&m_mutex);
        m_latest = QImage();
    }
    m_gst->stop.store(false);
    m_gst->eosSeen.store(false);
    m_gst->park.store(false);
    m_gst->rebuild.store(false);
    m_gst->pendingSeekMs.store(-1);
    m_gst->seekRequestMs.store(-1);
    m_gst->wantState.store(int(PlaybackState::Playing));
    m_gst->posMs.store(-1);
    m_gst->durMs.store(-1);
    m_gst->thread = std::thread(&GstVideoFileSource::workerLoop, this);
    m_pollTimer->start();
    return true;
}

void GstVideoFileSource::close()
{
    m_pollTimer->stop();
    if (m_gst == nullptr)
        return;
    m_gst->stop.store(true);
    if (m_gst->thread.joinable())
        m_gst->thread.join();
    teardown();
    {
        QMutexLocker lock(&m_mutex);
        m_latest = QImage();
    }
    m_open = false;
    setState(Stopped);
    m_positionMs = 0;
    m_durationMs = 0;
}

GstElement* GstVideoFileSource::pipelineRef()
{
    if (m_gst == nullptr)
        return nullptr;
    QMutexLocker lock(&m_gst->mutex);
    return m_gst->pipeline != nullptr ? GST_ELEMENT(gst_object_ref(m_gst->pipeline))
                                      : nullptr;
}

void GstVideoFileSource::teardown()
{
    GstElement* pipeline = nullptr;
    GstBus* bus = nullptr;
    {
        QMutexLocker lock(&m_gst->mutex);
        pipeline = m_gst->pipeline;
        bus = m_gst->bus;
        m_gst->pipeline = nullptr;
        m_gst->sink = nullptr;
        m_gst->bus = nullptr;
    }
    if (pipeline != nullptr) {
        gst_element_set_state(pipeline, GST_STATE_NULL);
        if (bus != nullptr)
            gst_object_unref(bus);
        gst_object_unref(pipeline);
    }
    m_gst->posMs.store(-1);   // no live pipeline = nothing to report
    m_gst->durMs.store(-1);
}

// ------------------------------------------------------------------ //
// Worker: own the pipeline, pull frames, watch the bus
// ------------------------------------------------------------------ //

bool GstVideoFileSource::buildPipeline()
{
    // Settings -> Video decode may have changed since the last build:
    // re-apply the rank policy (Hardware default / Software) per pipeline.
    video::applyDecoderRanks();

    // uridecodebin instead of playbin: the appsink takes the decoder's
    // native 4:2:0 output (NV12 from v4l2h264dec/v4l2h265dec, I420 from
    // the software decoders) and the pull loop converts it with the NEON
    // engine. playbin with an RGBx sink left the V4L2 hardware path out
    // of reach for H.265 files.
    GstElement* pipeline = gst_pipeline_new("evision-file");
    GstElement* decode = gst_element_factory_make("uridecodebin", "dec");
    GstElement* sink = gst_element_factory_make("appsink", "videosink");
    if (pipeline == nullptr || decode == nullptr || sink == nullptr) {
        if (decode != nullptr)
            gst_object_unref(decode);
        if (sink != nullptr)
            gst_object_unref(sink);
        if (pipeline != nullptr)
            gst_object_unref(pipeline);
        m_open = false;
        setError(QStringLiteral(
            "GStreamer: uridecodebin/appsink missing — install gst-plugins-base."));
        return false;
    }

    g_object_set(sink,
                 "emit-signals", FALSE,
                 "sync", TRUE,          // present at the file's own pace
                 "max-buffers", 1,
                 "drop", TRUE,
                 nullptr);
    // Pin the sink to the formats the NEON engine converts. Left open, the
    // qcom V4L2 decoder negotiates Y444_10LE (its native 4:4:4-10 output) and
    // nothing reaches the screen; demanding NV12/I420 makes it configure the
    // hardware 4:2:0 path, and the software decoders fit as I420.
    GstCaps* sinkCaps =
        gst_caps_from_string("video/x-raw, format=(string){NV12, I420}");
    g_object_set(sink, "caps", sinkCaps, nullptr);
    gst_caps_unref(sinkCaps);

    const QByteArray uri =
        QUrl::fromLocalFile(m_path).toString(QUrl::FullyEncoded).toUtf8();
    g_object_set(decode, "uri", uri.constData(), nullptr);

    gst_bin_add_many(GST_BIN(pipeline), decode, sink, nullptr);
    // Dynamic pads: video -> appsink, audio -> fakesink (see the handler).
    g_signal_connect(decode, "pad-added", G_CALLBACK(onFileDecodePadAdded),
                     pipeline);

    GstBus* bus = gst_element_get_bus(pipeline);
    {
        QMutexLocker lock(&m_gst->mutex);
        m_gst->pipeline = pipeline;
        m_gst->sink = sink;
        m_gst->bus = bus;
    }

    // Preroll: catches "not a video", missing decoder and a decode error
    // before the first pull.
    gst_element_set_state(pipeline, GST_STATE_PAUSED);
    const GstStateChangeReturn pre =
        gst_element_get_state(pipeline, nullptr, nullptr, 5 * GST_SECOND);
    if (pre == GST_STATE_CHANGE_FAILURE) {
        teardown();
        m_open = false;
        setError(QStringLiteral("Playback error: %1 could not be opened.")
                     .arg(QFileInfo(m_path).fileName()));
        return false;
    }

    gint64 durationNs = 0;
    if (gst_element_query_duration(pipeline, GST_FORMAT_TIME, &durationNs)
        && GST_CLOCK_TIME_IS_VALID(durationNs))
        m_gst->durMs.store(qint64(durationNs / GST_MSECOND));

    // Deferred start position: a seek requested while parked / between builds
    // is carried into runPipeline, which applies it on its first turn with a
    // NON-flushing ACCURATE seek — before any sample is pulled. A flushing
    // seek wedges the qcom V4L2 decoder even on a fresh preroll.
    const qint64 pending = m_gst->pendingSeekMs.exchange(-1);
    if (pending >= 0)
        m_gst->seekRequestMs.store(pending);

    // Parked/stopped while this build was running: preroll only — the
    // worker tears the pipeline down next, no Playing flicker in between.
    if (m_gst->park.load() || m_gst->stop.load()) {
        gst_element_set_state(pipeline, GST_STATE_PAUSED);
        return true;
    }
    // A rebuild after a seek on a paused transport must come up PAUSED:
    // runPipeline applies the carried target and reveals its frame, then
    // parks the transport back on PAUSED.
    PlaybackState target = PlaybackState(m_gst->wantState.load());
    if (target == PlaybackState::Stopped)
        target = PlaybackState::Playing;   // fresh build from Stopped plays
    gst_element_set_state(pipeline, target == PlaybackState::Paused
                                        ? GST_STATE_PAUSED
                                        : GST_STATE_PLAYING);
    QMetaObject::invokeMethod(this, [this, target] {
        m_explicitStop = false;
        setState(target);
        promotePolled();   // the worker's duration query -> GUI members
        emit progressChanged(m_positionMs, m_durationMs);
    }, Qt::QueuedConnection);
    return true;
}

void GstVideoFileSource::workerLoop()
{
    if (!gst_is_initialized())
        gst_init(nullptr, nullptr);

    while (!m_gst->stop.load()) {
        if (!buildPipeline())
            break;
        runPipeline();
        teardown();
        if (m_gst->stop.load())
            break;
        // Parked at end of stream (or after Stop): idle until Play/Seek asks
        // for a fresh pipeline. The GUI never waits on a GStreamer call here.
        while (!m_gst->stop.load() && m_gst->park.load()
               && !m_gst->rebuild.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        m_gst->park.store(false);
        m_gst->rebuild.store(false);
    }
    teardown();
}

void GstVideoFileSource::runPipeline()
{
    bool frameRateReported = false;
    bool formatWarned = false;
    // Venus NV12 lives in an uncached DMA-BUF mapping; little cores read
    // it 9x slower (see BigCoreAffinity.h).
    video::pinThreadToBigCores();
    // Cached-heap twin of the Venus NV12 planes: converting
    // straight from the DMA-BUF mapping costs 11.1 ms/frame at 1080p even
    // on big cores, the copy + convert costs 2.9 + 2.6 (see GstYuvPlanes.h).
    std::vector<std::uint8_t> yuvScratch;
    auto lastPosPoll = std::chrono::steady_clock::now();
    // Paused-seek reveal: the appsink delivers nothing while the pipeline is
    // PAUSED (basesink prerolls), so after a seek on a paused transport the
    // worker plays just long enough for the frame at/after the target to be
    // published, then returns to PAUSED. Bounded by the deadline.
    qint64 revealTargetMs = -1;
    auto revealDeadline = std::chrono::steady_clock::now();
    auto restorePaused = [this] {
        if (m_gst->wantState.load() != int(PlaybackState::Paused))
            return;   // the user pressed Play meanwhile: stay PLAYING
        if (GstElement* pipeline = pipelineRef()) {
            gst_element_set_state(pipeline, GST_STATE_PAUSED);
            gst_object_unref(pipeline);
        }
    };
    while (!m_gst->stop.load() && !m_gst->park.load()
           && !m_gst->rebuild.load()) {
        // Seek requests run here, on the worker (never on the GUI
        // thread). ACCURATE WITHOUT FLUSH is the only formulation the qcom
        // V4L2 decoder survives — a flush seek never returns, while this one
        // completes in 3-4 ms and decoding continues at the target for both
        // codecs, forward and backward.
        const qint64 wantSeek = m_gst->seekRequestMs.exchange(-1);
        if (wantSeek >= 0) {
            if (GstElement* pipeline = pipelineRef()) {
                // A non-flush seek on a PAUSED sink wedges FOREVER once any
                // appsink pull ran after the pause: the app's own pull loop
                // makes that state unavoidable (a probe showed that pulls of
                // 10-200 ms after PAUSED all hang, a seek on the freshly
                // paused sink returns in 3 ms, and resuming PLAYING first
                // makes it return in 5-69 ms). So resume BEFORE seeking;
                // the reveal below parks the transport back on PAUSED.
                const bool paused =
                    m_gst->wantState.load() == int(PlaybackState::Paused);
                if (paused)
                    gst_element_set_state(pipeline, GST_STATE_PLAYING);
                const gboolean ok = gst_element_seek(
                    pipeline, m_rate, GST_FORMAT_TIME,
                    GstSeekFlags(GST_SEEK_FLAG_ACCURATE),
                    GST_SEEK_TYPE_SET, gint64(wantSeek) * GST_MSECOND,
                    GST_SEEK_TYPE_NONE, GST_CLOCK_TIME_NONE);
                if (ok) {
                    m_gst->eosSeen.store(false);
                    if (paused) {
                        revealTargetMs = wantSeek;
                        revealDeadline = std::chrono::steady_clock::now()
                                         + std::chrono::milliseconds(2000);
                    }
                } else if (paused) {
                    restorePaused();   // no seek: do not stay PLAYING
                }
                gst_object_unref(pipeline);
            }
        }
        if (revealTargetMs >= 0
            && std::chrono::steady_clock::now() >= revealDeadline) {
            qWarning("TDIAG reveal deadline hit");                   // TEMP-DIAG
            restorePaused();   // target frame never surfaced: never stay PLAYING
            revealTargetMs = -1;
        }
        // Position/duration poll at 5 Hz ON THE WORKER: the same gst
        // calls on the GUI thread froze the window when the pipeline wedged.
        // The GUI timer only reads the atomics this fills.
        const auto now = std::chrono::steady_clock::now();
        if (now - lastPosPoll >= std::chrono::milliseconds(200)) {
            lastPosPoll = now;
            if (GstElement* pipeline = pipelineRef()) {
                gint64 posNs = 0;
                gint64 durNs = 0;
                // A pending seek owns the reported position until it applies:
                // the old segment must not snap the slider back.
                if (m_gst->pendingSeekMs.load() < 0
                    && m_gst->seekRequestMs.load() < 0
                    && gst_element_query_position(pipeline, GST_FORMAT_TIME, &posNs)
                    && GST_CLOCK_TIME_IS_VALID(posNs))
                    m_gst->posMs.store(qint64(posNs / GST_MSECOND));
                if (m_gst->durMs.load() <= 0
                    && gst_element_query_duration(pipeline, GST_FORMAT_TIME, &durNs)
                    && GST_CLOCK_TIME_IS_VALID(durNs))
                    m_gst->durMs.store(qint64(durNs / GST_MSECOND));
                gst_object_unref(pipeline);
            }
        }
        // Ref'd snapshot, then the (blocking) pull runs outside the mutex:
        // the GUI position timer must never wait for a stalled sample.
        GstAppSink* appSink = nullptr;
        {
            QMutexLocker lock(&m_gst->mutex);
            if (m_gst->sink != nullptr)
                appSink = GST_APP_SINK(gst_object_ref(m_gst->sink));
        }
        GstSample* sample = appSink != nullptr
            ? gst_app_sink_try_pull_sample(appSink, 50 * GST_MSECOND)
            : nullptr;
        if (sample != nullptr) {
            GstCaps* caps = gst_sample_get_caps(sample);
            GstBuffer* buffer = gst_sample_get_buffer(sample);
            int width = 0;
            int height = 0;
            if (caps != nullptr && gst_caps_get_size(caps) > 0) {
                const GstStructure* st = gst_caps_get_structure(caps, 0);
                gst_structure_get_int(st, "width", &width);
                gst_structure_get_int(st, "height", &height);
                if (!frameRateReported) {
                    const gchar* rate =
                        gst_structure_get_string(st, "framerate");
                    gint num = 0;
                    gint den = 0;
                    if (rate != nullptr
                        && std::sscanf(rate, "%d/%d", &num, &den) == 2
                        && num > 0 && den > 0) {
                        const double fps = double(num) / double(den);
                        if (fps > 0.5 && fps < 240.0) {
                            m_frameRate = fps;
                            emit frameRateChanged(fps);
                        }
                    }
                    frameRateReported = true;
                }
            }
            if (caps != nullptr && buffer != nullptr && width > 0 && height > 0) {
                GstMapInfo map;
                if (gst_buffer_map(buffer, &map, GST_MAP_READ)) {
                    const video::GstYuvInfo yuvInfo =
                        video::gstYuvInfo(caps, buffer, map, width, height);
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
                            const GstClockTime pts = GST_BUFFER_PTS(buffer);
                            const qint64 srcMs = GST_CLOCK_TIME_IS_VALID(pts)
                                ? qint64(pts / GST_MSECOND)
                                : 0;
                            publishFrame(image, srcMs);
                            // Paused-seek reveal done: the target frame is on
                            // screen, go back to PAUSED and stop pulling.
                            if (revealTargetMs >= 0 && srcMs >= revealTargetMs) {
                                restorePaused();
                                revealTargetMs = -1;
                            }
                        }
                    } else if (!formatWarned) {
                        formatWarned = true;
                        qWarning("GstVideoFileSource: unsupported pixel format %s",
                                 yuvInfo.format != nullptr
                                     ? yuvInfo.format
                                     : "(none)");
                    }
                    gst_buffer_unmap(buffer, &map);
                }
            }
            gst_sample_unref(sample);
        }

        if (appSink != nullptr) {
            if (gst_app_sink_is_eos(appSink) && !m_gst->eosSeen.exchange(true)) {
                QMetaObject::invokeMethod(this, &GstVideoFileSource::handleEndOfStream,
                                          Qt::QueuedConnection);
            }
            gst_object_unref(appSink);
            appSink = nullptr;
        }

        GstMessage* msg = nullptr;
        GstBus* bus = nullptr;
        {
            QMutexLocker lock(&m_gst->mutex);
            if (m_gst->bus != nullptr)
                bus = GST_BUS(gst_object_ref(m_gst->bus));
        }
        if (bus != nullptr) {
            msg = gst_bus_timed_pop_filtered(
                bus, 0, GstMessageType(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
            gst_object_unref(bus);
        }
        if (msg != nullptr) {
            if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
                GError* err = nullptr;
                gst_message_parse_error(msg, &err, nullptr);
                const QString text =
                    QStringLiteral("Playback error: %1")
                        .arg(err != nullptr ? QString::fromUtf8(err->message)
                                            : QStringLiteral("unknown error"));
                if (err != nullptr)
                    g_error_free(err);
                QMetaObject::invokeMethod(this, [this, text] {
                    m_gst->park.store(true);   // worker tears down; no gst on GUI
                    setState(Stopped);
                    setError(text);
                }, Qt::QueuedConnection);
            } else if (!m_gst->eosSeen.exchange(true)) {
                QMetaObject::invokeMethod(this, &GstVideoFileSource::handleEndOfStream,
                                          Qt::QueuedConnection);
            }
            gst_message_unref(msg);
        }
    }
}

void GstVideoFileSource::publishFrame(const QImage& image, qint64 srcMs)
{
    bool sizeChanged = false;
    {
        QMutexLocker lock(&m_mutex);
        sizeChanged = m_latest.size() != image.size();
        m_latest = image;
        m_latestSrcMs = srcMs;
        m_latestCaptureMs = monoMsNow();
        ++m_frameSeq;
    }
    if (sizeChanged)
        emit videoSizeChanged(image.size());
}

Frame GstVideoFileSource::grabFrame()
{
    Frame f;
    QMutexLocker lock(&m_mutex);
    if (m_latest.isNull())
        return f;
    f.image = m_latest;
    f.valid = true;
    f.sequence = m_frameSeq;
    f.timestampMs = m_latestSrcMs;
    f.captureMs = m_latestCaptureMs;
    f.dequeuedMs = m_latestCaptureMs;    // playbin appsink sample
    f.convertedMs = m_latestCaptureMs;
    f.grabMs = monoMsNow();
    f.deliveredMs = f.grabMs;
    return f;
}

// ------------------------------------------------------------------ //
// Transport
// ------------------------------------------------------------------ //

void GstVideoFileSource::handleEndOfStream()
{
    if (!m_open)
        return;
    m_gst->eosSeen.store(false);
    if (m_loop && !m_explicitStop) {
        // Loop: the worker rebuilds the pipeline at the start. A flushing
        // seek at EOS deadlocks the qcom V4L2 decoder.
        m_gst->rebuild.store(true);
        return;
    }
    // Park at the start, transport ready to play again (video-band rule:
    // slider back to 0, button in "ready" state). The
    // worker tears the pipeline down and idles — no seek on EOS.
    m_gst->park.store(true);
    m_gst->posMs.store(-1);
    m_explicitStop = false;
    m_positionMs = 0;
    setState(Stopped);
    emit progressChanged(m_positionMs, m_durationMs);
}

// GUI thread: NO GStreamer calls here. The worker fills posMs/durMs;
// this only moves them into the GUI-owned members and reports progress.
// An optimistic write (seek, stop, EOS) stores -1 into the cache, so a stale
// sample can never snap the slider back.
bool GstVideoFileSource::promotePolled()
{
    bool changed = false;
    const qint64 pos = m_gst->posMs.load();
    if (pos >= 0 && pos != m_positionMs) {
        m_positionMs = pos;
        changed = true;
    }
    const qint64 dur = m_gst->durMs.load();
    if (dur > 0 && dur != m_durationMs) {
        m_durationMs = dur;
        changed = true;
    }
    return changed;
}

void GstVideoFileSource::pollPosition()
{
    if (promotePolled())
        emit progressChanged(m_positionMs, m_durationMs);
}

void GstVideoFileSource::play()
{
    m_explicitStop = false;
    m_gst->wantState.store(int(PlaybackState::Playing));
    m_gst->eosSeen.store(false);
    if (m_gst->park.load()) {
        // Parked at end of stream / after Stop: the worker rebuilds the
        // pipeline from the start (no seek on a live EOS pipeline). A rate
        // changed while parked is carried as a seek to the start.
        m_gst->pendingSeekMs.store(m_rateDirty ? 0 : -1);
        m_gst->park.store(false);
        m_gst->rebuild.store(true);
        return;
    }
    if (GstElement* pipeline = pipelineRef()) {
        gst_element_set_state(pipeline, GST_STATE_PLAYING);
        gst_object_unref(pipeline);
        // Deferred rate change from the paused transport: re-issue the
        // current position so the new rate takes effect.
        if (m_rateDirty) {
            m_gst->seekRequestMs.store(qMax<qint64>(0, m_positionMs));
            m_gst->posMs.store(-1);
            m_rateDirty = false;
        }
        setState(Playing);
        return;
    }
    if (m_open)   // between builds: ask the worker for one
        m_gst->rebuild.store(true);
}

void GstVideoFileSource::pause()
{
    m_explicitStop = true;   // parked by the user: no loop restart
    m_gst->wantState.store(int(PlaybackState::Paused));
    GstElement* pipeline = pipelineRef();
    if (pipeline == nullptr)
        return;
    gst_element_set_state(pipeline, GST_STATE_PAUSED);
    gst_object_unref(pipeline);
    setState(Paused);
}

void GstVideoFileSource::stopPlayback()
{
    m_explicitStop = true;
    m_gst->wantState.store(int(PlaybackState::Stopped));
    m_gst->eosSeen.store(false);
    m_gst->pendingSeekMs.store(-1);
    m_gst->posMs.store(-1);
    m_positionMs = 0;
    setState(Stopped);
    emit progressChanged(m_positionMs, m_durationMs);
    if (m_open)
        m_gst->park.store(true);   // worker tears down; Play rebuilds at 0
}

void GstVideoFileSource::seek(qint64 positionMs)
{
    m_explicitStop = false;   // an explicit seek re-arms the loop
    if (!m_open)
        return;
    const qint64 clamped =
        m_durationMs > 0 ? qBound<qint64>(0, positionMs, m_durationMs) : qMax<qint64>(0, positionMs);
    m_gst->eosSeen.store(false);
    m_rateDirty = false;   // a seek carries the current rate
    m_gst->posMs.store(-1);   // drop the pre-seek sample; fresh frames refill
    if (GstElement* pipeline = pipelineRef()) {
        // Live pipeline: the worker applies a NON-flushing ACCURATE seek
        // (never on the GUI thread). No flush, no rebuild: a
        // GST_SEEK_FLAG_FLUSH seek never returns inside the qcom V4L2
        // decoder (H.264/H.265, PLAYING and preroll), while the non-flush
        // seek completes in 3-4 ms and decoding continues at the target.
        gst_object_unref(pipeline);
        m_gst->seekRequestMs.store(clamped);
    } else {
        // Parked / between builds: carry the target into the next build.
        if (m_gst->wantState.load() == int(PlaybackState::Stopped))
            m_gst->wantState.store(int(PlaybackState::Playing));   // seek resumes
        m_gst->pendingSeekMs.store(clamped);
        m_gst->park.store(true);
        m_gst->rebuild.store(true);
    }
    m_positionMs = clamped;
    emit progressChanged(m_positionMs, m_durationMs);
}

void GstVideoFileSource::stepForward()
{
    pause();
    const qint64 step = qMax<qint64>(1, qRound(frameDurationMs()));
    seek(m_positionMs + step);
}

void GstVideoFileSource::setRate(double rate)
{
    m_rate = qBound(0.25, rate, 4.0);
    m_rateDirty = true;
    // GStreamer has no standalone rate change: the rate rides on the seek
    // arguments, so re-issue the current position on the worker (non-flush,
    // same path as a user seek). While paused the change is deferred — the
    // next play()/seek() carries it.
    if (m_open && m_state == Playing) {
        if (GstElement* pipeline = pipelineRef()) {
            gst_object_unref(pipeline);
            m_gst->seekRequestMs.store(qMax<qint64>(0, m_positionMs));
            m_gst->posMs.store(-1);
            m_rateDirty = false;
        }
    }
}

} // namespace evision

#endif // EVISION_HAS_GSTREAMER
