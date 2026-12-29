#include "HlsPlayer.h"

#include "UrlTools.h"
#include "core/FrameSource.h"
#include "video/BigCoreAffinity.h"
#include "video/GstDecodePref.h"
#include "video/GstYuvPlanes.h"
#include "video/YuvConvert.h"

#include <QRegularExpression>
#include <QPair>
#include <QVector>

#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>

#ifdef EVISION_GST_HAVE_HEADERS
#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#else
#include "GstMini.h"
#endif

namespace evision::social {
namespace {

constexpr GstClockTime kPollNs = 100ull * 1000ull * 1000ull;

void gstEnsureInit()
{
    static std::once_flag once;
    std::call_once(once, [] {
        gst_init(nullptr, nullptr);
        video::applyDecoderRanks();
    });
}

bool hasFactory(const char* name)
{
    GstElementFactory* factory = gst_element_factory_find(name);
    if (factory == nullptr)
        return false;
    gst_object_unref(factory);
    return true;
}

QString escapeGstString(QString s)
{
    s.replace(QLatin1Char('\\'), QLatin1String("\\\\"));
    s.replace(QLatin1Char('"'), QLatin1String("\\\""));
    return s;
}

QString sanitizeError(const QString& text)
{
    static const QRegularExpression urlRe(
        QStringLiteral("https?://[^\\s\"'<>]+"));
    QString result = text;
    QVector<QPair<int, int>> spans;
    auto it = urlRe.globalMatch(text);
    while (it.hasNext()) {
        const auto m = it.next();
        spans.push_back({int(m.capturedStart()), int(m.capturedLength())});
    }
    for (int i = spans.size() - 1; i >= 0; --i) {
        const int pos = spans.at(i).first;
        const int len = spans.at(i).second;
        result.replace(pos, len, maskedUrl(text.mid(pos, len)));
    }
    return result;
}

QString errorFromMessage(GstMessage* message)
{
    GError* error = nullptr;
    gchar* debug = nullptr;
    gst_message_parse_error(message, &error, &debug);
    QString text;
    if (error != nullptr && error->message != nullptr)
        text = QString::fromUtf8(error->message);
    if (debug != nullptr) {
        if (!text.isEmpty())
            text += QStringLiteral(" (");
        text += QString::fromUtf8(debug);
        if (!text.endsWith(QLatin1Char(')')))
            text += QLatin1Char(')');
    }
    if (error != nullptr)
        g_error_free(error);
    if (debug != nullptr)
        g_free(debug);
    if (text.isEmpty())
        text = QStringLiteral("GStreamer pipeline error");
    return sanitizeError(text);
}

} // namespace

HlsPlayer::HlsPlayer() = default;
HlsPlayer::~HlsPlayer() = default;

bool HlsPlayer::play(const QString& playlistUrl, std::atomic<bool>* stop,
                     const Callbacks& callbacks)
{
    gstEnsureInit();
    // Settings -> Video decode may have changed since the previous
    // session: ranks are re-applied on every build, never mid-stream.
    video::applyDecoderRanks();
    // Venus NV12 arrives in an uncached DMA-BUF mapping whose read speed
    // collapses on little cores (9x, see BigCoreAffinity.h); the paced
    // pull loop would otherwise wake on an idle A55 and pay 10 ms for a
    // copy that costs 1 ms on a big core.
    video::pinThreadToBigCores();

    // Hardware = the Venus V4L2 decoder (default); Software = FFmpeg.
    // YouTube live HLS is AVC only, so H.265 never appears here.
    const bool hardware =
        video::decodeMode() == video::DecodeMode::Hardware;
    const QString decoder = hardware
        ? (hasFactory("v4l2h264dec") ? QStringLiteral("v4l2h264dec")
                                     : QStringLiteral("avdec_h264"))
        : (hasFactory("avdec_h264") ? QStringLiteral("avdec_h264")
                                    : QStringLiteral("v4l2h264dec"));

    // YouTube HLS segments are MPEG-TS: hlsdemux emits the container,
    // tsdemux selects the video pad, then the H.264 elementary stream.
    // The sink runs unsynced: playback speed is calibrated explicitly by
    // the broadcaster's own PTS in the pull loop below. Relying on a
    // plain sink drained the whole DVR window at 2-3x until the live
    // edge — no frames exist beyond it and the picture froze (it seeks
    // to the right time but runs too fast until it hits the end of the
    // stream and stops).
    // The sink does NOT drop: a full queue blocks the streaming thread,
    // so the whole pipeline is throttled to the delivery rate below and
    // hlsdemux stays near the live edge instead of racing to its end.
    // The appsink takes the decoder's native 4:2:0 output (NV12 from
    // v4l2*dec, I420 from avdec_h264) and the pull loop converts it with
    // the NEON engine: videoconvert's single-threaded NV12 -> RGB pass
    // over Venus-mapped buffers ran at 7.3 fps on 720p.
    const QString description = QStringLiteral(
        "souphttpsrc location=\"%1\" is-live=true ! "
        "hlsdemux ! tsdemux ! video/x-h264 ! h264parse ! %2 ! "
        "appsink name=socialsink max-buffers=4 drop=false sync=false")
        .arg(escapeGstString(playlistUrl), decoder);
    const QByteArray descriptionUtf8 = description.toUtf8();

    GError* parseError = nullptr;
    GstElement* pipeline = gst_parse_launch(descriptionUtf8.constData(),
                                            &parseError);
    if (pipeline == nullptr) {
        QString text = QStringLiteral("cannot build the HLS pipeline");
        if (parseError != nullptr && parseError->message != nullptr) {
            text += QStringLiteral(": ");
            text += QString::fromUtf8(parseError->message);
        }
        if (parseError != nullptr)
            g_error_free(parseError);
        if (callbacks.onError)
            callbacks.onError(sanitizeError(text));
        return false;
    }

    GstBus* bus = gst_element_get_bus(pipeline);
    GstElement* sinkElement = gst_bin_get_by_name(
        reinterpret_cast<GstBin*>(pipeline), "socialsink");

    auto cleanup = [&] {
        if (bus != nullptr)
            gst_bus_set_flushing(bus, 1);
        if (pipeline != nullptr)
            gst_element_set_state(pipeline, GST_STATE_NULL);
        if (sinkElement != nullptr) {
            gst_object_unref(sinkElement);
            sinkElement = nullptr;
        }
        if (bus != nullptr) {
            gst_object_unref(bus);
            bus = nullptr;
        }
        if (pipeline != nullptr) {
            gst_object_unref(pipeline);
            pipeline = nullptr;
        }
    };

    if (bus == nullptr || sinkElement == nullptr) {
        if (callbacks.onError)
            callbacks.onError(QStringLiteral("HLS pipeline has no appsink"));
        cleanup();
        return false;
    }

    const GstStateChangeReturn state =
        gst_element_set_state(pipeline, GST_STATE_PLAYING);
    if (state == GST_STATE_CHANGE_FAILURE) {
        if (callbacks.onError)
            callbacks.onError(QStringLiteral("cannot start the HLS pipeline"));
        cleanup();
        return false;
    }

    GstAppSink* sink = reinterpret_cast<GstAppSink*>(sinkElement);
    bool gotFrame = false;
    bool sizeKnown = false;
    bool formatReported = false;
    bool convertReported = false;
    QSize lastSize;
    bool finished = false;
    // Watch for a silent pipeline: the legacy hlsdemux can still stall
    // without EOS when the live playlist stops refreshing. A stall is
    // reported as an error so the worker reconnects with a FRESH signed
    // URL (the resolver refetches the manifest every attempt) instead of
    // polling forever. Startup may legitimately take 3-15 s, so the
    // pre-first-frame limit is looser. A stall means the SINK is empty —
    // not "time since the last frame": the pacing wait below sleeps up
    // to one source step (segments are 5 s) with a full sink, and live
    // playback legitimately pauses one segment at the live edge. One
    // breadcrumb per gap.
    constexpr qint64 kStallBeforeFirstMs = 20000;
    // After the first frame the sink stays fed by a buffered segment at
    // the live edge; an empty sink for longer than one target duration
    // (5 s) plus margin means the CDN refuses the next segment
    // (a user-visible freeze, confirmed on the board). The source
    // rolls sessions in the background, so this limit is only the
    // fallback for when no successor is ready in time.
    constexpr qint64 kStallAfterFirstMs = 8000;
    qint64 emptySinceMs = -1;
    bool gapReported = false;
    // Playback-speed calibration against the broadcaster's own clock:
    // calibrate the playback rate from the source video's chronological
    // timestamps, otherwise playback stutters again. Every HLS sample
    // carries its PTS; hold each frame until the source clock says it is
    // due. Pacing
    // is DELTA-based (prev sample -> this sample): YouTube fragments may
    // restart the timestamp base at a fragment boundary, and an absolute
    // anchor would turn every such jump into a fast-forward burst. A
    // non-positive or absurd (>5 s) step means a reset/drop: deliver at
    // once and re-seed from the new timeline. The paced span counter
    // sums only accepted steps, so the per-session ratio is a true
    // speed measurement.
    qint64 prevPtsMs = -1;
    qint64 prevDeliverMs = 0;
    qint64 pacedSourceMs = 0;
    qint64 firstWallMs = 0;
    qint64 lastDeliverMs = 0;
    int pacedFrames = 0;
    int paceResets = 0;
    // Cached-heap twin of the Venus NV12 planes: converting
    // straight from the DMA-BUF mapping costs 5.4 ms/frame at 720p even on
    // big cores, copy + convert costs 1.3 + 2.2 (see GstYuvPlanes.h).
    std::vector<std::uint8_t> yuvScratch;

    while (!finished) {
        if (stop != nullptr && stop->load()) {
            finished = true;
            break;
        }
        if (callbacks.onTick)
            callbacks.onTick();

        GstSample* sample = gst_app_sink_try_pull_sample(sink, kPollNs);
        if (sample != nullptr) {
            GstBuffer* buffer = gst_sample_get_buffer(sample);
            GstCaps* caps = gst_sample_get_caps(sample);
            int width = 0;
            int height = 0;
            if (caps != nullptr && gst_caps_get_size(caps) > 0) {
                GstStructure* structure = gst_caps_get_structure(caps, 0);
                gst_structure_get_int(structure, "width", &width);
                gst_structure_get_int(structure, "height", &height);
            }

            // Speed calibration on the source PTS (see the anchor note
            // above): wait until this frame is due, in short slices so
            // the stop flag stays responsive.
            const GstClockTime pts =
                buffer != nullptr ? GST_BUFFER_PTS(buffer)
                                  : GST_CLOCK_TIME_NONE;
            if (GST_CLOCK_TIME_IS_VALID(pts)) {
                const qint64 ptsMs = qint64(pts / GST_MSECOND);
                if (prevPtsMs >= 0) {
                    const qint64 step = ptsMs - prevPtsMs;
                    if (step > 0 && step <= 5000) {
                        pacedSourceMs += step;
                        const qint64 dueMs = prevDeliverMs + step;
                        while (monoMsNow() < dueMs) {
                            if (stop != nullptr && stop->load())
                                break;
                            if (callbacks.onTick)
                                callbacks.onTick();
                            const qint64 left = dueMs - monoMsNow();
                            std::this_thread::sleep_for(
                                std::chrono::milliseconds(
                                    left < 1 ? 1 : left > 20 ? 20 : left));
                        }
                    } else {
                        ++paceResets;   // timestamp reset or skipped span
                    }
                }
                prevPtsMs = ptsMs;
                prevDeliverMs = monoMsNow();
                if (pacedFrames == 0)
                    firstWallMs = prevDeliverMs;
                lastDeliverMs = prevDeliverMs;
                ++pacedFrames;
            }

            if (width > 0 && height > 0 && buffer != nullptr) {
                if (!sizeKnown || lastSize != QSize(width, height)) {
                    sizeKnown = true;
                    lastSize = QSize(width, height);
                    if (callbacks.onVideoSize)
                        callbacks.onVideoSize(lastSize);
                }

                GstMapInfo map{};
                if (gst_buffer_map(buffer, &map, GST_MAP_READ)) {
                    const qint64 captureMs = monoMsNow();
                    const video::GstYuvInfo yuvInfo =
                        video::gstYuvInfo(caps, buffer, map, width, height);
                    if (yuvInfo.supported) {
                        QImage image(width, height, QImage::Format_RGB32);
                        if (!image.isNull()) {
                            qint64 copyMs = 0;   // cached-copy share
                            yuv::View view = yuvInfo.view;
                            if (video::gstYuvNeedsCachedCopy(yuvInfo)) {
                                const qint64 copyStartMs = monoMsNow();
                                view = video::gstYuvCopyToCached(yuvInfo.view,
                                                                 yuvScratch);
                                copyMs = monoMsNow() - copyStartMs;
                            }
                            view.out = reinterpret_cast<std::uint32_t*>(
                                image.bits());
                            view.outStridePx = int(image.bytesPerLine() / 4);
                            yuv::convertImageParallel(
                                view, yuvInfo.colorSpace, yuv::kDefaultThreads);
                            const qint64 convertedMs = monoMsNow();
                            if (!convertReported) {
                                convertReported = true;
                                const char* memName = "?";
#ifdef EVISION_GST_HAVE_HEADERS
                                GstMemory* mem0 =
                                    buffer != nullptr
                                        ? gst_buffer_peek_memory(buffer, 0)
                                        : nullptr;
                                if (mem0 != nullptr && mem0->allocator != nullptr)
                                    memName = GST_OBJECT_NAME(mem0->allocator);
#endif
                                std::fprintf(
                                    stderr,
                                    "[SOCIAL] %s %dx%d -> RGB32: %lld ms "
                                    "(%d threads, copy %lld ms) stride %d/%d "
                                    "map %zu mem %s\n",
                                    yuvInfo.format != nullptr
                                        ? yuvInfo.format
                                        : "4:2:0",
                                    width, height,
                                    static_cast<long long>(convertedMs
                                                           - captureMs),
                                    yuv::kDefaultThreads,
                                    static_cast<long long>(copyMs),
                                    yuvInfo.view.yStride, yuvInfo.view.uvStride,
                                    std::size_t(map.size), memName);
                            }
                            gotFrame = true;
                            if (callbacks.onFrame)
                                callbacks.onFrame(image, captureMs,
                                                  convertedMs);
                        }
                    } else if (!formatReported) {
                        // One breadcrumb per session: a format the converter
                        // does not know (e.g. 10-bit P010 HEVC).
                        formatReported = true;
                        std::fprintf(stderr,
                                     "[SOCIAL] unsupported pixel format %s\n",
                                     yuvInfo.format != nullptr
                                         ? yuvInfo.format
                                         : "(none)");
                    }
                    gst_buffer_unmap(buffer, &map);
                }
            }
            gst_sample_unref(sample);
            emptySinceMs = -1;
            if (gapReported) {
                gapReported = false;
                std::fprintf(stderr, "[SOCIAL] samples resumed\n");
            }
            continue;
        }

        const qint64 nowMs = monoMsNow();
        if (emptySinceMs < 0)
            emptySinceMs = nowMs;
        const qint64 silenceMs = nowMs - emptySinceMs;
        if (silenceMs > 8000 && !gapReported) {
            gapReported = true;
            std::fprintf(stderr, "[SOCIAL] sink empty for %lld ms\n",
                         static_cast<long long>(silenceMs));
        }
        const qint64 stallLimit = gotFrame ? kStallAfterFirstMs
                                           : kStallBeforeFirstMs;
        if (silenceMs > stallLimit) {
            // Self-heal: report the stall; the worker tears this pipeline
            // down and reconnects with a freshly signed manifest URL.
            const QString text =
                QStringLiteral("HLS stream stalled: no sample for %1 ms")
                    .arg(static_cast<long long>(silenceMs));
            std::fprintf(stderr, "[SOCIAL] %s (reconnecting)\n",
                         qPrintable(text));
            if (callbacks.onError)
                callbacks.onError(text);
            finished = true;
            break;
        }

        if (gst_app_sink_is_eos(sink)) {
            std::fprintf(stderr, "[SOCIAL] EOS from the pipeline\n");
            if (callbacks.onEos)
                callbacks.onEos();
            finished = true;
            break;
        }

        // Non-blocking error poll: the streaming thread must keep pulling.
        GstMessage* message = gst_bus_timed_pop_filtered(
            bus, 0, GST_MESSAGE_ERROR);
        if (message != nullptr) {
            const QString text = errorFromMessage(message);
            std::fprintf(stderr, "[SOCIAL] bus error: %s\n", qPrintable(text));
            gst_message_unref(message);
            if (callbacks.onError)
                callbacks.onError(text);
            finished = true;
            break;
        }
    }

    // One calibration line per pipeline session (not a heartbeat): the
    // paced source span / wall span ratio proves the playback speed.
    // ~1.00 = the picture runs exactly on the broadcaster's clock.
    if (pacedFrames > 1 && pacedSourceMs > 0) {
        const qint64 wallMs = lastDeliverMs - firstWallMs;
        if (wallMs > 0) {
            std::fprintf(stderr,
                         "[SOCIAL] paced %d frames: source %lld ms / wall "
                         "%lld ms (x%.2f, resets %d)\n",
                         pacedFrames, static_cast<long long>(pacedSourceMs),
                         static_cast<long long>(wallMs),
                         double(pacedSourceMs) / double(wallMs), paceResets);
        }
    }

    cleanup();
    return gotFrame;
}

} // namespace evision::social
