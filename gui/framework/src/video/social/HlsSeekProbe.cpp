#include "HlsSeekProbe.h"

#include "core/FrameSource.h"

#include <QEventLoop>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>

#include <chrono>
#include <cstdio>
#include <future>
#include <mutex>

#ifdef EVISION_GST_HAVE_HEADERS
#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#else
#include "GstMini.h"
#endif

namespace evision::social {
namespace {

constexpr GstClockTime kPollNs = 200ull * 1000ull * 1000ull;

void gstEnsureInit()
{
    static std::once_flag once;
    std::call_once(once, [] { gst_init(nullptr, nullptr); });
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

// The variant playlist URL is signed and usually not nested, so the media
// playlist sits next to it. The resolver may have picked a master, in
// which case there are no #EXTINF lines; the caller then treats the
// window as unknown.
struct PlaylistInfo {
    bool ok = false;
    int segments = 0;
    qint64 windowMs = -1;
};

PlaylistInfo fetchPlaylist(const QString& url, int timeoutMs)
{
    PlaylistInfo info;
    QNetworkAccessManager manager;
    QNetworkRequest request{QUrl(url)};
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
    QNetworkReply* reply = manager.get(request);

    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    timer.start(timeoutMs);
    loop.exec();

    if (reply->isFinished() && reply->error() == QNetworkReply::NoError) {
        const QString text = QString::fromUtf8(reply->readAll());
        qint64 sumMs = 0;
        int segments = 0;
        const QStringList lines = text.split(QLatin1Char('\n'));
        for (const QString& line : lines) {
            const QString t = line.trimmed();
            if (!t.startsWith(QLatin1String("#EXTINF:")))
                continue;
            bool okNumber = false;
            const double seconds =
                t.mid(8).section(QLatin1Char(','), 0, 0).toDouble(&okNumber);
            if (okNumber && seconds > 0.0) {
                sumMs += qint64(seconds * 1000.0);
                ++segments;
            }
        }
        if (segments > 0) {
            info.ok = true;
            info.segments = segments;
            info.windowMs = sumMs;
        }
    }
    reply->deleteLater();
    return info;
}

// Mode B: seek BEFORE playback. Live runs proved the
// seek does not complete on a PLAYING pipeline (nor does draining the
// sink help). The canonical HLS "start at position" instead seeks while
// the pipeline is PAUSED and only then goes PLAYING. Needs a target PTS
// from an earlier run: the stream-relative clock is stable across
// pipelines.
SeekProbeReport runPausedStart(const QString& playlistUrl,
                               const SeekProbeConfig& config)
{
    SeekProbeReport report;
    report.targetMs = config.startTargetMs;

    const QString decoder = hasFactory("v4l2h264dec")
        ? QStringLiteral("v4l2h264dec")
        : QStringLiteral("avdec_h264");
    const QString description = QStringLiteral(
        "souphttpsrc location=\"%1\" is-live=true ! "
        "hlsdemux ! tsdemux ! video/x-h264 ! h264parse ! %2 ! "
        "videoconvert ! video/x-raw,format=RGB ! "
        "appsink name=startsink max-buffers=4 drop=false sync=false")
        .arg(escapeGstString(playlistUrl), decoder);
    const QByteArray descriptionUtf8 = description.toUtf8();

    GError* parseError = nullptr;
    GstElement* pipeline = gst_parse_launch(descriptionUtf8.constData(),
                                            &parseError);
    if (pipeline == nullptr) {
        report.error = QStringLiteral("cannot build the HLS pipeline");
        if (parseError != nullptr && parseError->message != nullptr)
            report.error += QStringLiteral(": ")
                + QString::fromUtf8(parseError->message);
        if (parseError != nullptr)
            g_error_free(parseError);
        return report;
    }
    GstBus* bus = gst_element_get_bus(pipeline);
    GstElement* sinkElement = gst_bin_get_by_name(
        reinterpret_cast<GstBin*>(pipeline), "startsink");
    if (bus == nullptr || sinkElement == nullptr) {
        report.error = QStringLiteral("HLS pipeline has no appsink");
        if (sinkElement != nullptr)
            gst_object_unref(sinkElement);
        if (bus != nullptr)
            gst_object_unref(bus);
        gst_object_unref(pipeline);
        return report;
    }
    GstAppSink* sink = reinterpret_cast<GstAppSink*>(sinkElement);

    if (gst_element_set_state(pipeline, GST_STATE_PAUSED)
        == GST_STATE_CHANGE_FAILURE) {
        report.error = QStringLiteral("cannot pause the HLS pipeline");
        gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_object_unref(sinkElement);
        gst_object_unref(bus);
        gst_object_unref(pipeline);
        return report;
    }
    const qint64 pausedStart = monoMsNow();
    bool paused = false;
    while (monoMsNow() - pausedStart < config.pausedPrerollTimeoutMs) {
        GstMessage* message = gst_bus_timed_pop_filtered(
            bus, 100ull * GST_MSECOND,
            GstMessageType(GST_MESSAGE_ASYNC_DONE | GST_MESSAGE_STATE_CHANGED
                           | GST_MESSAGE_ERROR));
        if (message != nullptr) {
            const bool isError =
                GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR;
            if (isError)
                report.error = QStringLiteral("bus error during preroll");
            const bool isAsyncDone =
                GST_MESSAGE_TYPE(message) == GST_MESSAGE_ASYNC_DONE;
            gst_message_unref(message);
            if (isError) {
                gst_element_set_state(pipeline, GST_STATE_NULL);
                gst_object_unref(sinkElement);
                gst_object_unref(bus);
                gst_object_unref(pipeline);
                return report;
            }
            if (isAsyncDone) {
                paused = true;
                break;
            }
        }
        GstState state = GST_STATE_VOID_PENDING;
        gst_element_get_state(pipeline, &state, nullptr, 0);
        if (state == GST_STATE_PAUSED) {
            paused = true;
            break;
        }
    }
    std::fprintf(stderr, "[SEEK] paused preroll=%d\n", int(paused));

    const GstClockTime targetNs =
        GstClockTime(config.startTargetMs) * GST_MSECOND;
    std::atomic<bool> seekDone{false};
    std::atomic<bool> seekResult{false};
    std::thread([&, pipeline, targetNs] {
        GstEvent* event = gst_event_new_seek(
            1.0, GST_FORMAT_TIME,
            GstSeekFlags(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE),
            GST_SEEK_TYPE_SET, targetNs,
            GST_SEEK_TYPE_NONE, GST_CLOCK_TIME_NONE);
        seekResult.store(gst_element_send_event(pipeline, event) != 0);
        seekDone.store(true);
    }).detach();
    const qint64 seekStart = monoMsNow();
    bool returnedInTime = false;
    while (monoMsNow() - seekStart < config.seekWatchdogMs) {
        GstSample* drain =
            gst_app_sink_try_pull_sample(sink, 20ull * GST_MSECOND);
        if (drain != nullptr)
            gst_sample_unref(drain);
        if (seekDone.load()) {
            returnedInTime = true;
            break;
        }
    }
    report.seekCallReturned = returnedInTime;
    if (returnedInTime)
        report.seekAccepted = seekResult.load();
    std::fprintf(stderr, "[SEEK] paused send_event returned=%d accepted=%d\n",
                 int(report.seekCallReturned), int(report.seekAccepted));

    if (!returnedInTime) {
        // The pipeline (and the stuck thread) die with the process, as in
        // the live mode; never unref what an ongoing call still uses.
        return report;
    }

    if (gst_element_set_state(pipeline, GST_STATE_PLAYING)
        == GST_STATE_CHANGE_FAILURE) {
        report.error = QStringLiteral("cannot play the HLS pipeline");
        gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_object_unref(sinkElement);
        gst_object_unref(bus);
        gst_object_unref(pipeline);
        return report;
    }

    const qint64 afterStart = monoMsNow();
    while (monoMsNow() - afterStart < config.watchAfterMs) {
        GstSample* sample =
            gst_app_sink_try_pull_sample(sink, kPollNs);
        if (sample != nullptr) {
            GstBuffer* buffer = gst_sample_get_buffer(sample);
            const GstClockTime pts = buffer != nullptr
                ? GST_BUFFER_PTS(buffer) : GST_CLOCK_TIME_NONE;
            if (GST_CLOCK_TIME_IS_VALID(pts)) {
                const qint64 ptsMs = qint64(pts / GST_MSECOND);
                ++report.framesAfter;
                if (report.firstPtsMs < 0)
                    report.firstPtsMs = ptsMs;
                if (report.afterMinPtsMs < 0 || ptsMs < report.afterMinPtsMs)
                    report.afterMinPtsMs = ptsMs;
                if (ptsMs > report.afterMaxPtsMs)
                    report.afterMaxPtsMs = ptsMs;
            }
            gst_sample_unref(sample);
        }
        GstMessage* message = gst_bus_timed_pop_filtered(bus, 0,
                                                         GST_MESSAGE_ERROR);
        if (message != nullptr) {
            report.error = QStringLiteral("bus error after the seek");
            gst_message_unref(message);
            break;
        }
        if (gst_app_sink_is_eos(sink)) {
            report.error = QStringLiteral("EOS after the seek");
            break;
        }
    }
    report.reachedStream = report.framesAfter > 0;
    // Did the new pipeline start at the requested point rather than at
    // the live edge? Allow one segment (~10 s) of slack.
    report.wentBack = report.afterMinPtsMs >= 0
        && report.afterMinPtsMs <= config.startTargetMs + 10000;
    std::fprintf(stderr,
                 "[SEEK] paused result: frames %d, pts [%lld..%lld], "
                 "target %lld, wentBack=%d\n",
                 report.framesAfter,
                 static_cast<long long>(report.afterMinPtsMs),
                 static_cast<long long>(report.afterMaxPtsMs),
                 static_cast<long long>(config.startTargetMs),
                 int(report.wentBack));

    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(sinkElement);
    gst_object_unref(bus);
    gst_object_unref(pipeline);
    return report;
}

} // namespace

SeekProbeReport runSeekProbe(const QString& playlistUrl,
                             const SeekProbeConfig& config,
                             std::atomic<bool>* stop)
{
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    gstEnsureInit();
    if (config.startTargetMs >= 0)
        return runPausedStart(playlistUrl, config);
    SeekProbeReport report;

    const QString decoder = hasFactory("v4l2h264dec")
        ? QStringLiteral("v4l2h264dec")
        : QStringLiteral("avdec_h264");

    // Same transport as HlsPlayer::play (one shared probe keeps the
    // experiment honest), minus the image conversion: PTS only.
    const QString description = QStringLiteral(
        "souphttpsrc location=\"%1\" is-live=true ! "
        "hlsdemux ! tsdemux ! video/x-h264 ! h264parse ! %2 ! "
        "videoconvert ! video/x-raw,format=RGB ! "
        "appsink name=seeksink max-buffers=4 drop=false sync=false")
        .arg(escapeGstString(playlistUrl), decoder);
    const QByteArray descriptionUtf8 = description.toUtf8();

    GError* parseError = nullptr;
    GstElement* pipeline = gst_parse_launch(descriptionUtf8.constData(),
                                            &parseError);
    if (pipeline == nullptr) {
        report.error = QStringLiteral("cannot build the HLS pipeline");
        if (parseError != nullptr && parseError->message != nullptr)
            report.error += QStringLiteral(": ")
                + QString::fromUtf8(parseError->message);
        if (parseError != nullptr)
            g_error_free(parseError);
        return report;
    }

    GstBus* bus = gst_element_get_bus(pipeline);
    GstElement* sinkElement = gst_bin_get_by_name(
        reinterpret_cast<GstBin*>(pipeline), "seeksink");

    auto cleanup = [&] {
        if (bus != nullptr)
            gst_bus_set_flushing(bus, 1);
        gst_element_set_state(pipeline, GST_STATE_NULL);
        if (sinkElement != nullptr)
            gst_object_unref(sinkElement);
        if (bus != nullptr)
            gst_object_unref(bus);
        gst_object_unref(pipeline);
    };

    if (bus == nullptr || sinkElement == nullptr) {
        report.error = QStringLiteral("HLS pipeline has no appsink");
        cleanup();
        return report;
    }

    if (gst_element_set_state(pipeline, GST_STATE_PLAYING)
        == GST_STATE_CHANGE_FAILURE) {
        report.error = QStringLiteral("cannot start the HLS pipeline");
        cleanup();
        return report;
    }

    GstAppSink* sink = reinterpret_cast<GstAppSink*>(sinkElement);
    auto pullPts = [&](qint64& ptsMs) {
        GstSample* sample = gst_app_sink_try_pull_sample(sink, kPollNs);
        if (sample == nullptr)
            return false;
        GstBuffer* buffer = gst_sample_get_buffer(sample);
        const GstClockTime pts = buffer != nullptr
            ? GST_BUFFER_PTS(buffer) : GST_CLOCK_TIME_NONE;
        const bool valid = GST_CLOCK_TIME_IS_VALID(pts);
        if (valid)
            ptsMs = qint64(pts / GST_MSECOND);
        gst_sample_unref(sample);
        return valid;
    };

    const qint64 warmupStart = monoMsNow();
    qint64 lastPtsMs = -1;
    while (monoMsNow() - warmupStart < config.warmupTimeoutMs) {
        if (stop != nullptr && stop->load()) {
            report.error = QStringLiteral("stopped");
            cleanup();
            return report;
        }
        qint64 ptsMs = -1;
        if (!pullPts(ptsMs))
            continue;
        if (report.firstPtsMs < 0)
            report.firstPtsMs = ptsMs;
        lastPtsMs = ptsMs;
        ++report.framesBefore;
        if (report.framesBefore >= config.minFramesBefore)
            break;
        GstMessage* message = gst_bus_timed_pop_filtered(bus, 0,
                                                         GST_MESSAGE_ERROR);
        if (message != nullptr) {
            report.error = QStringLiteral("bus error before the seek");
            gst_message_unref(message);
            cleanup();
            return report;
        }
    }
    if (report.framesBefore == 0) {
        report.error = QStringLiteral("no samples within %1 ms")
                           .arg(config.warmupTimeoutMs);
        cleanup();
        return report;
    }
    report.reachedStream = true;
    report.preSeekLastPtsMs = lastPtsMs;

    // Measure the retained window: the seek target must lie inside it or
    // hlsdemux waits forever for a segment the server no longer serves.
    const PlaylistInfo playlist =
        fetchPlaylist(playlistUrl, config.playlistTimeoutMs);
    report.playlistSegments = playlist.segments;
    report.playlistWindowMs = playlist.windowMs;
    std::fprintf(stderr, "[SEEK] playlist: segments=%d window=%lld ms\n",
                 playlist.segments,
                 static_cast<long long>(playlist.windowMs));

    qint64 backMs = config.backMs;
    if (playlist.ok) {
        // Leave one segment of margin before the oldest retained one.
        const qint64 safe = playlist.windowMs > 10000
            ? playlist.windowMs - 10000 : 0;
        backMs = qMin(backMs, safe);
    }
    report.effectiveBackMs = backMs;

    const qint64 targetMs =
        lastPtsMs > backMs ? lastPtsMs - backMs : 0;
    report.targetMs = targetMs;
    const GstClockTime targetNs = GstClockTime(targetMs) * GST_MSECOND;
    std::fprintf(stderr,
                 "[SEEK] live edge %lld ms -> target %lld ms (back %lld ms)\n",
                 static_cast<long long>(lastPtsMs),
                 static_cast<long long>(targetMs),
                 static_cast<long long>(backMs));

    // Mode C: pause the pipeline first. The demux already knows the
    // playlist and segments after the warmup, so a paused seek may be
    // accepted where a cold PAUSED pipeline refused it.
    if (config.pausedAfterWarmup) {
        gst_element_set_state(pipeline, GST_STATE_PAUSED);
        const qint64 pauseStart = monoMsNow();
        bool pausedNow = false;
        while (monoMsNow() - pauseStart < 10000) {
            GstSample* drain =
                gst_app_sink_try_pull_sample(sink, 20ull * GST_MSECOND);
            if (drain != nullptr)
                gst_sample_unref(drain);
            GstState state = GST_STATE_VOID_PENDING;
            gst_element_get_state(pipeline, &state, nullptr, 0);
            if (state == GST_STATE_PAUSED) {
                pausedNow = true;
                break;
            }
        }
        std::fprintf(stderr, "[SEEK] paused before seek=%d after %lld ms\n",
                     int(pausedNow),
                     static_cast<long long>(monoMsNow() - pauseStart));
    }

    // Run 1 + run 2 proved send_event blocks on this pipeline. Diagnosis
    // (run 2): the appsink runs max-buffers=4 drop=false — the streaming
    // thread sits blocked pushing into a FULL sink, and the flushing seek
    // waits forever for that thread. Run 3: send the seek from a helper
    // thread while THIS thread drains the sink, so the push unblocks and
    // the flush can complete.
    std::atomic<bool> seekDone{false};
    std::atomic<bool> seekResult{false};
    std::thread([&, pipeline, targetNs] {
        GstEvent* event = gst_event_new_seek(
            1.0, GST_FORMAT_TIME,
            GstSeekFlags(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_ACCURATE),
            GST_SEEK_TYPE_SET, targetNs,
            GST_SEEK_TYPE_NONE, GST_CLOCK_TIME_NONE);
        seekResult.store(gst_element_send_event(pipeline, event) != 0);
        seekDone.store(true);
    }).detach();

    const qint64 seekStart = monoMsNow();
    bool returnedInTime = false;
    int drained = 0;
    qint64 lastProgressMs = seekStart;
    while (monoMsNow() - seekStart < config.seekWatchdogMs) {
        GstSample* drain =
            gst_app_sink_try_pull_sample(sink, 20ull * GST_MSECOND);
        if (drain != nullptr) {
            gst_sample_unref(drain);
            ++drained;
        }
        if (monoMsNow() - lastProgressMs >= 2000) {
            std::fprintf(stderr,
                         "[SEEK] drain: pulled=%d done=%d after %lld ms\n",
                         drained, int(seekDone.load()),
                         static_cast<long long>(monoMsNow() - seekStart));
            lastProgressMs = monoMsNow();
        }
        if (seekDone.load()) {
            returnedInTime = true;
            break;
        }
    }
    report.seekCallReturned = returnedInTime;
    if (returnedInTime)
        report.seekAccepted = seekResult.load();
    std::fprintf(stderr, "[SEEK] send_event returned=%d accepted=%d\n",
                 int(report.seekCallReturned), int(report.seekAccepted));

    // A refused accurate seek still allows a key-unit retry (cheap).
    if (returnedInTime && !report.seekAccepted) {
        GstEvent* retry = gst_event_new_seek(
            1.0, GST_FORMAT_TIME,
            GstSeekFlags(GST_SEEK_FLAG_FLUSH | GST_SEEK_FLAG_KEY_UNIT),
            GST_SEEK_TYPE_SET, targetNs,
            GST_SEEK_TYPE_NONE, GST_CLOCK_TIME_NONE);
        report.seekAccepted = gst_element_send_event(pipeline, retry) != 0;
        std::fprintf(stderr, "[SEEK] key-unit retry accepted=%d\n",
                     int(report.seekAccepted));
    }

    // Mode C resumes playback after the paused seek.
    if (config.pausedAfterWarmup) {
        const GstStateChangeReturn resumed =
            gst_element_set_state(pipeline, GST_STATE_PLAYING);
        std::fprintf(stderr, "[SEEK] state->PLAYING ret=%d\n", int(resumed));
    }

    const qint64 afterStart = monoMsNow();
    while (monoMsNow() - afterStart < config.watchAfterMs) {
        if (stop != nullptr && stop->load())
            break;
        qint64 ptsMs = -1;
        if (pullPts(ptsMs)) {
            ++report.framesAfter;
            if (report.afterMinPtsMs < 0 || ptsMs < report.afterMinPtsMs)
                report.afterMinPtsMs = ptsMs;
            if (ptsMs > report.afterMaxPtsMs)
                report.afterMaxPtsMs = ptsMs;
        }
        GstMessage* message = gst_bus_timed_pop_filtered(bus, 0,
                                                         GST_MESSAGE_ERROR);
        if (message != nullptr) {
            report.error = QStringLiteral("bus error after the seek");
            gst_message_unref(message);
            break;
        }
        if (gst_app_sink_is_eos(sink)) {
            report.error = QStringLiteral("EOS after the seek");
            break;
        }
    }

    report.wentBack = report.afterMinPtsMs >= 0
        && report.afterMinPtsMs < report.preSeekLastPtsMs - 1000;

    std::fprintf(stderr,
                 "[SEEK] result: frames %d -> %d, pts after [%lld..%lld], "
                 "wentBack=%d, returned=%d accepted=%d\n",
                 report.framesBefore, report.framesAfter,
                 static_cast<long long>(report.afterMinPtsMs),
                 static_cast<long long>(report.afterMaxPtsMs),
                 int(report.wentBack), int(report.seekCallReturned),
                 int(report.seekAccepted));

    // A seek thread still stuck inside GStreamer must not be joined: the
    // pipeline (and the thread) are leaked and die with the process.
    if (returnedInTime)
        cleanup();
    return report;
}

} // namespace evision::social
