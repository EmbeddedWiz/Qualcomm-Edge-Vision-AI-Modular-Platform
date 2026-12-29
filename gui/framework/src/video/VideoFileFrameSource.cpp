#include "video/VideoFileFrameSource.h"

#include <QFileInfo>
#include <QMutexLocker>
#include <QUrl>

#ifdef EVISION_HAS_GSTREAMER
#include "video/GstVideoFileSource.h"
#endif

#ifdef EVISION_HAS_MULTIMEDIA
#include <QMediaMetaData>
#include <QMediaPlayer>
#include <QVideoFrame>
#include <QVideoSink>
#endif

namespace evision {

VideoFileFrameSource::VideoFileFrameSource(QObject* parent)
    : FrameSource(parent)
{
}

VideoFileFrameSource::VideoFileFrameSource(const QString& path, QObject* parent)
    : FrameSource(parent)
    , m_path(path)
{
}

VideoFileFrameSource::~VideoFileFrameSource()
{
#ifdef EVISION_HAS_GSTREAMER
    if (m_gst != nullptr)
        m_gst->close();   // QObject child: deleted by ~QObject
#endif
#ifdef EVISION_HAS_MULTIMEDIA
    if (m_player != nullptr) {
        m_player->stop();
        m_player->setSource(QUrl());
    }
#endif
}

QSize VideoFileFrameSource::videoSize() const
{
    return m_size;
}

double VideoFileFrameSource::frameDurationMs() const
{
    return m_frameRate > 0.0 ? 1000.0 / m_frameRate : 40.0;
}

void VideoFileFrameSource::setError(const QString& text)
{
    m_error = text;
    emit playbackError(text);
}

#ifdef EVISION_HAS_MULTIMEDIA

void VideoFileFrameSource::ensurePlayer()
{
    if (m_player != nullptr)
        return;
    // Child of this source: the decoder dies with it, no manual teardown.
    m_player = new QMediaPlayer(this);
    m_sink = new QVideoSink(m_player);
    m_player->setVideoSink(m_sink);
    QObject::connect(m_sink, &QVideoSink::videoFrameChanged, this,
                     &VideoFileFrameSource::onVideoFrame);
    QObject::connect(m_player, &QMediaPlayer::positionChanged, this,
                     [this](qint64 pos) {
        m_positionMs = pos;
        emit progressChanged(m_positionMs, m_durationMs);
    });
    QObject::connect(m_player, &QMediaPlayer::durationChanged, this,
                     [this](qint64 dur) {
        m_durationMs = dur;
        emit progressChanged(m_positionMs, m_durationMs);
    });
    QObject::connect(m_player, &QMediaPlayer::mediaStatusChanged, this,
                     [this](QMediaPlayer::MediaStatus status) {
        using MS = QMediaPlayer::MediaStatus;
        if (status == MS::LoadedMedia || status == MS::BufferedMedia)
            refreshMetadata();
        if (status == MS::EndOfMedia) {
            // Natural end of file: loop only if asked, and never after a
            // user Stop (see m_explicitStop).
            const bool restart = m_loop && !m_explicitStop;
            m_explicitStop = false;
            if (restart) {
                m_player->setPosition(0);
                m_player->play();
            } else {
                // No loop: park at the START, transport ready to play
                // again (slider back to 0, the play button ready to start).
                m_player->stop();          // rewinds local files to 0
                m_positionMs = 0;
                emit progressChanged(m_positionMs, m_durationMs);
                setState(Stopped);
            }
        }
    });
    QObject::connect(m_player, &QMediaPlayer::playbackStateChanged, this,
                     [this](QMediaPlayer::PlaybackState st) {
        using PS = QMediaPlayer::PlaybackState;
        setState(st == PS::PlayingState ? Playing
                  : st == PS::PausedState ? Paused
                                          : Stopped);
    });
    QObject::connect(m_player, &QMediaPlayer::errorOccurred, this,
                     [this](QMediaPlayer::Error, const QString& text) {
        if (text.isEmpty())
            return;
        setError(QStringLiteral("Playback error: %1").arg(text));
    });
}

void VideoFileFrameSource::refreshMetadata()
{
    if (m_player == nullptr)
        return;
    const QMediaMetaData md = m_player->metaData();
    bool ok = false;
    const double fps = md.value(QMediaMetaData::VideoFrameRate).toDouble(&ok);
    if (ok && fps > 0.5 && fps < 240.0)
        m_frameRate = fps;
    m_size = md.value(QMediaMetaData::Resolution).toSize();
    if (m_size.isEmpty() && m_sink != nullptr)
        m_size = m_sink->videoSize();
}

void VideoFileFrameSource::applySource()
{
    ensurePlayer();
    m_open = true;
    m_explicitStop = false;   // a fresh source starts on its own
    m_player->setSource(QUrl::fromLocalFile(m_path));
    m_player->setPlaybackRate(m_rate);
    // Opened for viewing: start at once (the list's Pause/Stop take over).
    m_player->play();
}

#else  // no Qt Multimedia in this build

void VideoFileFrameSource::ensurePlayer() {}
void VideoFileFrameSource::refreshMetadata() {}
void VideoFileFrameSource::applySource() {}

#endif

bool VideoFileFrameSource::open(const QString& spec)
{
#ifdef EVISION_HAS_GSTREAMER
    const QString gstWant = spec.trimmed().isEmpty() ? m_path : spec.trimmed();
    if (gstWant.isEmpty()) {
        m_error = QStringLiteral("No video file selected.");
        return false;
    }
    const QFileInfo gstInfo(gstWant);
    if (!gstInfo.exists() || !gstInfo.isFile()) {
        m_error = QStringLiteral("Video file not found: %1").arg(gstWant);
        return false;
    }
    const QString gstPath = gstInfo.absoluteFilePath();
    if (m_open && gstPath == m_path)
        return true;   // the view binding's no-op (shared source)
    m_path = gstPath;
    m_error.clear();
    {
        QMutexLocker lock(&m_mutex);
        m_latest = QImage();
    }
    if (m_gst == nullptr) {
        m_gst = new GstVideoFileSource(this);
        QObject::connect(m_gst, &GstVideoFileSource::stateChanged, this,
                         [this](int s) {
            m_state = PlaybackState(s);
            emit stateChanged(s);
        });
        QObject::connect(m_gst, &GstVideoFileSource::progressChanged, this,
                         [this](qint64 pos, qint64 dur) {
            m_positionMs = pos;
            m_durationMs = dur;
            emit progressChanged(pos, dur);
        });
        QObject::connect(m_gst, &GstVideoFileSource::playbackError, this,
                         &VideoFileFrameSource::playbackError);
        QObject::connect(m_gst, &GstVideoFileSource::videoSizeChanged, this,
                         [this](QSize size) { m_size = size; });
        QObject::connect(m_gst, &GstVideoFileSource::frameRateChanged, this,
                         [this](double fps) { m_frameRate = fps; });
    }
    m_gst->setLoop(m_loop);
    m_gst->setRate(m_rate);
    if (!m_gst->open(gstPath)) {
        m_error = m_gst->lastError();
        return false;
    }
    m_open = true;
    return true;
#elif defined(EVISION_HAS_MULTIMEDIA)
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
    // Absolute path, always: a relative URL plays through the GStreamer
    // backend yet reports no duration/position (Qt 6.4.2, Ubuntu 24.04 —
    // the seek row stayed at 0:00 with "_testdata/x.mp4").
    // The same absolutised path is the identity used to detect the no-op
    // re-open from a second view.
    const QString absPath = info.absoluteFilePath();
    // Empty spec on the ALREADY OPEN file = the view binding's no-op; a
    // second view shares the same decoder/position.
    if (m_open && absPath == m_path) {
        m_error.clear();
        return true;
    }
    m_path = absPath;
    m_error.clear();
    {
        // Only the pixels are dropped; m_frameSeq keeps counting so the
        // metrics de-dupe never mistakes a reopened file for old frames.
        QMutexLocker lock(&m_mutex);
        m_latest = QImage();
#ifdef EVISION_HAS_MULTIMEDIA
        m_pending = QVideoFrame();
        m_pendingValid = false;
#endif
    }
    applySource();
    return true;
#else
    Q_UNUSED(spec);
    m_error = QStringLiteral(
        "Qt Multimedia is not available in this build — video-file input "
        "is disabled (install the Qt Multimedia module to enable it).");
    emit playbackError(m_error);
    return false;
#endif
}

void VideoFileFrameSource::close()
{
#ifdef EVISION_HAS_GSTREAMER
    if (m_gst != nullptr)
        m_gst->close();
#endif
#ifdef EVISION_HAS_MULTIMEDIA
    if (m_player != nullptr) {
        m_player->stop();
        m_player->setSource(QUrl());
    }
#endif
    m_open = false;
    setState(Stopped);
    m_positionMs = 0;
    m_durationMs = 0;
    {
        QMutexLocker lock(&m_mutex);
        m_latest = QImage();
#ifdef EVISION_HAS_MULTIMEDIA
        m_pending = QVideoFrame();
        m_pendingValid = false;
#endif
    }
}

Frame VideoFileFrameSource::grabFrame()
{
    // The latest DECODED frame is handed to every pull: several views may
    // share one source (the desk allows more than one video window), and a
    // consuming hand-out starved all but the fastest puller. `sequence` is
    // the frame's decode revision, not the delivery count, so VideoView
    // presents it once per view and VideoMetrics measures it once overall.
    Frame f;
#ifdef EVISION_HAS_GSTREAMER
    if (m_gst != nullptr)
        return m_gst->grabFrame();   // owned playbin backend
#endif
#ifdef EVISION_HAS_MULTIMEDIA
    // Convert the freshly decoded frame HERE, outside the sink callback:
    // toImage() inside videoFrameChanged tears down the GStreamer pipeline
    // on Qt 6.4.2 (see the pending-frame note in the header). The QVideoFrame
    // is refcounted, so it stays valid after the callback returns.
    QVideoFrame pending;
    qint64 pendingSrcMs = 0;
    qint64 pendingArrivalMs = 0;
    {
        QMutexLocker lock(&m_mutex);
        if (m_pendingValid) {
            pending = m_pending;
            pendingSrcMs = m_pendingSrcMs;
            pendingArrivalMs = m_pendingArrivalMs;
            m_pending = QVideoFrame();
            m_pendingValid = false;
        }
    }
    if (pending.isValid()) {
        const QImage image = pending.toImage();
        pending = QVideoFrame();   // release the decoder buffer at once
        if (!image.isNull()) {
            QMutexLocker lock(&m_mutex);
            m_latest = image.convertToFormat(QImage::Format_RGB32);
            m_latestSrcMs = pendingSrcMs;
            m_latestCaptureMs = pendingArrivalMs;
            ++m_frameSeq;
            if (m_size.isEmpty())
                m_size = image.size();
        }
    }
#endif
    QMutexLocker lock(&m_mutex);
    if (m_latest.isNull())
        return f;   // nothing decoded yet
    f.image = m_latest;
    f.valid = true;
    f.sequence = m_frameSeq;
    // SOURCE video clock (the seek slider's time); processing stamps are
    // monotonic and set below — the two are never mixed.
    f.timestampMs = m_latestSrcMs;
    f.captureMs = m_latestCaptureMs;
    f.dequeuedMs = m_latestCaptureMs;    // decoder surfaced the frame
    f.convertedMs = m_latestCaptureMs;   // conversion finished right there
    f.grabMs = monoMsNow();
    f.deliveredMs = f.grabMs;
    return f;
}

#ifdef EVISION_HAS_MULTIMEDIA

void VideoFileFrameSource::onVideoFrame(const QVideoFrame& frame)
{
    if (!frame.isValid())
        return;
    // Hand the frame over UNCONVERTED (refcounted copy, no pixel work).
    // The QImage build happens on the next pull — see grabFrame(). Only
    // the newest frame is kept: the views want the latest picture, not a
    // backlog. The arrival stamp is taken here so the capture->show metric
    // still measures the decoder's own delivery.
    QMutexLocker lock(&m_mutex);
    m_pending = frame;
    m_pendingSrcMs = frame.startTime() >= 0 ? frame.startTime() / 1000 : 0;
    m_pendingArrivalMs = monoMsNow();
    m_pendingValid = true;
}

#else

void VideoFileFrameSource::onVideoFrame(const QVideoFrame&) {}

#endif

void VideoFileFrameSource::setState(PlaybackState s)
{
    if (m_state == s)
        return;
    m_state = s;
    emit stateChanged(int(s));
}

void VideoFileFrameSource::play()
{
#ifdef EVISION_HAS_GSTREAMER
    if (m_gst != nullptr) {
        m_explicitStop = false;
        m_gst->play();
        return;
    }
#endif
#ifdef EVISION_HAS_MULTIMEDIA
    m_explicitStop = false;
    if (m_player != nullptr)
        m_player->play();
#else
    setError(QStringLiteral("Qt Multimedia is not available in this build."));
#endif
}

void VideoFileFrameSource::pause()
{
#ifdef EVISION_HAS_GSTREAMER
    if (m_gst != nullptr) {
        m_explicitStop = true;   // parked by the user: no loop restart
        m_gst->pause();
        return;
    }
#endif
#ifdef EVISION_HAS_MULTIMEDIA
    m_explicitStop = true;   // parked by the user: no loop restart
    if (m_player != nullptr)
        m_player->pause();
#endif
}

void VideoFileFrameSource::stopPlayback()
{
#ifdef EVISION_HAS_GSTREAMER
    if (m_gst != nullptr) {
        m_explicitStop = true;
        m_gst->stopPlayback();
        return;
    }
#endif
#ifdef EVISION_HAS_MULTIMEDIA
    m_explicitStop = true;
    if (m_player != nullptr) {
        m_player->stop();
        // QMediaPlayer::stop() rewinds to 0 for local files.
    }
#endif
    setState(Stopped);
}

void VideoFileFrameSource::seek(qint64 positionMs)
{
#ifdef EVISION_HAS_GSTREAMER
    if (m_gst != nullptr) {
        m_explicitStop = false;   // an explicit seek re-arms the loop
        m_gst->seek(positionMs);
        return;
    }
#endif
#ifdef EVISION_HAS_MULTIMEDIA
    m_explicitStop = false;   // an explicit seek re-arms the loop
    if (m_player != nullptr)
        m_player->setPosition(qBound<qint64>(0, positionMs, m_durationMs));
#else
    Q_UNUSED(positionMs);
#endif
}

void VideoFileFrameSource::stepForward()
{
    // No native single-step in either backend: hold the playback paused
    // and seek one source-frame duration ahead. The next decoded frame
    // lands through the usual sink path, so the picture advances once.
#ifdef EVISION_HAS_GSTREAMER
    if (m_gst != nullptr) {
        m_gst->stepForward();   // updates the source clock itself
        return;
    }
#endif
    pause();
    const qint64 step = qMax<qint64>(1, qRound(frameDurationMs()));
    seek(m_positionMs + step);
}

void VideoFileFrameSource::setRate(double rate)
{
    m_rate = qBound(0.25, rate, 4.0);
#ifdef EVISION_HAS_GSTREAMER
    if (m_gst != nullptr) {
        m_gst->setRate(m_rate);
        return;
    }
#endif
#ifdef EVISION_HAS_MULTIMEDIA
    if (m_player != nullptr)
        m_player->setPlaybackRate(m_rate);
#endif
}

void VideoFileFrameSource::setLoop(bool on)
{
    m_loop = on;
#ifdef EVISION_HAS_GSTREAMER
    if (m_gst != nullptr)
        m_gst->setLoop(on);
#endif
}

} // namespace evision
