#include "video/NetworkStreamFrameSource.h"

#include <QAuthenticator>
#include <QMutexLocker>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSslError>
#include <QTimer>

#ifdef EVISION_HAS_MULTIMEDIA
#include <QMediaPlayer>
#include <QVideoFrame>
#include <QVideoSink>
#endif

#ifdef EVISION_HAS_GSTREAMER
#include "video/GstRtspFrameSource.h"
#endif

namespace evision {

// ================================================================== //
// MjpegMultipartParser
// ================================================================== //

void MjpegMultipartParser::setBoundary(const QByteArray& boundary)
{
    QByteArray b = boundary.trimmed();
    if (b.size() >= 2 && b.startsWith('"') && b.endsWith('"'))
        b = b.mid(1, b.size() - 2);
    while (b.startsWith("--"))
        b = b.mid(2);
    m_boundary = b;
    reset();
}

void MjpegMultipartParser::reset()
{
    m_buf.clear();
    m_stage = Stage::SearchBoundary;
    m_need = 0;
    m_skipped = 0;
}

void MjpegMultipartParser::feed(const QByteArray& data, QVector<QByteArray>* out)
{
    if (out == nullptr || m_boundary.isEmpty())
        return;
    m_buf.append(data);
    const QByteArray delim = "--" + m_boundary;

    for (;;) {
        switch (m_stage) {
        case Stage::SearchBoundary: {
            const int p = m_buf.indexOf(delim);
            if (p < 0) {
                // Keep just enough tail to spot a boundary split across chunks.
                if (m_buf.size() > delim.size())
                    m_buf = m_buf.right(delim.size() - 1);
                return;
            }
            m_buf.remove(0, p + delim.size());
            if (m_buf.startsWith("--")) {      // closing boundary
                m_buf.remove(0, 2);
                if (m_buf.startsWith("\r\n"))
                    m_buf.remove(0, 2);
                else if (m_buf.startsWith('\n'))
                    m_buf.remove(0, 1);
                m_stage = Stage::SearchBoundary;
                continue;
            }
            // The delimiter line ends in CRLF, not part of the headers.
            if (m_buf.startsWith("\r\n"))
                m_buf.remove(0, 2);
            else if (m_buf.startsWith('\n'))
                m_buf.remove(0, 1);
            m_stage = Stage::Headers;
            continue;
        }
        case Stage::Headers: {
            int end = m_buf.indexOf("\r\n\r\n");
            int sep = 4;
            if (end < 0) {
                end = m_buf.indexOf("\n\n");
                sep = 2;
            }
            if (end < 0) {
                if (m_buf.size() > maxHeaderBytes) {   // desync
                    m_buf.clear();
                    m_stage = Stage::SearchBoundary;
                }
                return;
            }
            const QByteArray head = m_buf.left(end);
            m_buf.remove(0, end + sep);
            int len = -1;
            for (const QByteArray& rawLine : head.split('\n')) {
                const QByteArray line = rawLine.trimmed();
                if (line.toLower().startsWith("content-length:")) {
                    bool ok = false;
                    const int v = line.mid(15).trimmed().toInt(&ok);
                    if (ok)
                        len = v;
                }
            }
            if (len > 0 && len <= maxPayloadBytes) {
                m_need = len;
                m_stage = Stage::PayloadLength;
            } else {
                m_stage = Stage::PayloadToBoundary;
            }
            continue;
        }
        case Stage::PayloadLength: {
            if (m_buf.size() < m_need)
                return;
            out->append(m_buf.left(m_need));
            m_buf.remove(0, m_need);
            m_need = 0;
            m_stage = Stage::SearchBoundary;
            continue;
        }
        case Stage::PayloadToBoundary: {
            const int p = m_buf.indexOf(delim);
            if (p < 0) {
                if (m_buf.size() > maxPayloadBytes) {   // desync: skip it
                    ++m_skipped;
                    m_buf.clear();
                    m_stage = Stage::SearchBoundary;
                } else if (m_buf.size() > maxPendingBytes) {
                    m_buf.clear();
                    m_stage = Stage::SearchBoundary;
                }
                return;
            }
            QByteArray payload = m_buf.left(p);
            if (payload.endsWith("\r\n"))
                payload.chop(2);
            else if (payload.endsWith('\n'))
                payload.chop(1);
            if (!payload.isEmpty())
                out->append(payload);
            // The delimiter stays for the next round (SearchBoundary).
            m_buf.remove(0, p);
            m_stage = Stage::SearchBoundary;
            continue;
        }
        }
    }
}

// ================================================================== //
// NetworkStreamFrameSource — static seams
// ================================================================== //

QUrl NetworkStreamFrameSource::buildStreamUrl(const QString& url,
                                              const QString& user,
                                              const QString& password)
{
    QUrl u(url.trimmed());
    if (!user.isEmpty() || !password.isEmpty()) {
        u.setUserName(user);
        u.setPassword(password);
    }
    return u;
}

QByteArray NetworkStreamFrameSource::basicAuthorization(const QString& user,
                                                        const QString& password)
{
    return "Basic " + (user + QLatin1Char(':') + password).toUtf8().toBase64();
}

QString NetworkStreamFrameSource::hostKey(const QString& url)
{
    const QUrl u(url.trimmed());
    int port = u.port();
    if (port < 0) {
        const QString s = u.scheme().toLower();
        if (s == QLatin1String("https"))      port = 443;
        else if (s == QLatin1String("rtsps")) port = 322;
        else if (s == QLatin1String("rtsp"))  port = 554;
        else                                  port = 80;
    }
    return QStringLiteral("%1_%2").arg(u.host()).arg(port);
}

QByteArray NetworkStreamFrameSource::boundaryFromContentType(const QByteArray& contentType)
{
    QByteArray b;
    for (const QByteArray& rawPart : contentType.split(';')) {
        const QByteArray part = rawPart.trimmed();
        if (part.toLower().startsWith("boundary=")) {
            b = part.mid(9).trimmed();
            break;
        }
    }
    if (b.size() >= 2 && b.startsWith('"') && b.endsWith('"'))
        b = b.mid(1, b.size() - 2);
    while (b.startsWith("--"))
        b = b.mid(2);
    return b;
}

bool NetworkStreamFrameSource::transientError(QNetworkReply::NetworkError e)
{
    switch (e) {
    case QNetworkReply::ConnectionRefusedError:
    case QNetworkReply::RemoteHostClosedError:
    case QNetworkReply::HostNotFoundError:
    case QNetworkReply::TimeoutError:
    // The 8 s transfer timeout aborts a quiet reply with this error —
    // exactly the "Operation canceled" seen 5..10 s into a
    // live stream. It is NOT a dead camera.
    case QNetworkReply::OperationCanceledError:
    case QNetworkReply::TemporaryNetworkFailureError:
    case QNetworkReply::NetworkSessionFailedError:
    case QNetworkReply::ProtocolFailure:
    case QNetworkReply::UnknownNetworkError:
        return true;
    default:
        return false;
    }
}

int NetworkStreamFrameSource::reconnectDelayMs(int attempt)
{
    // 2 s for the first three tries (a blip is usually back at once),
    // then 4, 8, 10 s — a cap, never a give-up.
    static const int kBackoff[] = {2000, 2000, 2000, 4000, 8000, 10000};
    constexpr int kCount = int(sizeof(kBackoff) / sizeof(kBackoff[0]));
    if (attempt <= 1)
        return kBackoff[0];
    return kBackoff[qMin(attempt, kCount) - 1];
}

// ================================================================== //
// NetworkStreamFrameSource — lifecycle
// ================================================================== //

NetworkStreamFrameSource::NetworkStreamFrameSource(QObject* parent)
    : FrameSource(parent)
{
    m_retryTimer = new QTimer(this);
    m_retryTimer->setSingleShot(true);
    connect(m_retryTimer, &QTimer::timeout, this, [this] { startStream(); });
    m_frameWatchdog = new QTimer(this);
    m_frameWatchdog->setSingleShot(true);
    connect(m_frameWatchdog, &QTimer::timeout, this,
            &NetworkStreamFrameSource::onFrameWatchdog);
}

NetworkStreamFrameSource::~NetworkStreamFrameSource()
{
    close();
#ifdef EVISION_HAS_MULTIMEDIA
    delete m_pending;
    m_pending = nullptr;
#endif
}

void NetworkStreamFrameSource::setCredentials(const QString& user,
                                              const QString& password)
{
    m_user = user;
    m_password = password;
}

QString NetworkStreamFrameSource::displayUrl() const
{
    QUrl u = m_url;
    u.setPassword(QString());
    return u.toString(QUrl::RemovePassword);
}

QSize NetworkStreamFrameSource::videoSize() const
{
    QMutexLocker lock(&m_mutex);
    return m_size;
}

bool NetworkStreamFrameSource::open(const QString& spec)
{
    const QString want = spec.trimmed();
    // Empty spec on an already open stream = the view binding's no-op.
    if (want.isEmpty()) {
        if (m_open) {
            m_error.clear();
            return true;
        }
        m_error = QStringLiteral("No camera URL selected.");
        emit streamError(m_error);
        return false;
    }

    const QUrl u = buildStreamUrl(want, m_user, m_password);
    if (!u.isValid() || u.host().isEmpty()) {
        m_error = QStringLiteral("Invalid camera URL: %1").arg(want);
        emit streamError(m_error);
        return false;
    }
    const QString scheme = u.scheme().toLower();
    const bool mjpeg = (scheme == QLatin1String("http") || scheme == QLatin1String("https"));
    const bool rtsp = (scheme == QLatin1String("rtsp") || scheme == QLatin1String("rtsps"));
    if (!mjpeg && !rtsp) {
        m_error = QStringLiteral(
            "Unsupported camera URL scheme \"%1\" (use http/https MJPEG or rtsp/rtsps).")
            .arg(u.scheme());
        emit streamError(m_error);
        return false;
    }
    if (rtsp) {
#ifndef EVISION_HAS_MULTIMEDIA
        m_error = QStringLiteral(
            "Qt Multimedia is not available in this build — RTSP input is disabled. "
            "Use the camera's http(s) MJPEG URL instead.");
        emit streamError(m_error);
        return false;
#endif
    }

    // Same URL and credentials already live: a second view's rebind.
    if (m_open && u == m_url) {
        m_error.clear();
        return true;
    }

    close();
    m_url = u;
    m_spec = want;
    m_mode = mjpeg ? Mjpeg : Rtsp;
    m_open = true;
    m_stopping = false;
    m_error.clear();
    m_lastFailure.clear();
    m_tlsRefusal.clear();
    m_attempts = 0;
    m_warnedSelfSigned = false;
    m_contentChecked = false;
    // "Found but silent" ladder: measured from this open() only.
    m_openStartMs = monoMsNow();
    m_httpStatus = 0;
    m_contentType.clear();
    m_bodyBytes = 0;
    m_framesSinceOpen = 0;
    m_silentReported = false;
    m_parser.reset();
    startStream();
    return true;
}

void NetworkStreamFrameSource::close()
{
    m_stopping = true;
    if (m_retryTimer != nullptr)
        m_retryTimer->stop();
    if (m_frameWatchdog != nullptr)
        m_frameWatchdog->stop();
    if (m_reply != nullptr) {
        QNetworkReply* reply = m_reply;
        m_reply = nullptr;
        disconnect(reply, nullptr, this, nullptr);
        reply->abort();
        reply->deleteLater();
    }
    stopRtsp();
#ifdef EVISION_HAS_MULTIMEDIA
    if (m_pending != nullptr)
        *m_pending = QVideoFrame();
#endif
    m_parser.reset();
    {
        QMutexLocker lock(&m_mutex);
        m_latest = QImage();
    }
    m_open = false;
    setState(Stopped);
}

// ------------------------------------------------------------------ //
// HTTP(S) MJPEG path
// ------------------------------------------------------------------ //

void NetworkStreamFrameSource::startStream()
{
    if (!m_open || m_stopping)
        return;

    // Every attempt gets a fresh first-frame window: a camera that
    // answers but sends nothing must be reported, not waited on forever
    // (the camera was found and the transport works, but no frames arrive).
    armFrameWatchdog();

    if (m_mode == Rtsp) {
        startRtsp();
        return;
    }

    if (m_nam == nullptr) {
        m_nam = new QNetworkAccessManager(this);
        // A camera that asks for a login after the preemptive header failed
        // gets the stored credentials without a user prompt (GUI demo).
        connect(m_nam, &QNetworkAccessManager::authenticationRequired, this,
                [this](QNetworkReply*, QAuthenticator* auth) {
            if (!m_user.isEmpty() || !m_password.isEmpty()) {
                auth->setUser(m_user);
                auth->setPassword(m_password);
            }
        });
    }

    QNetworkRequest req(m_url);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     QNetworkRequest::NoLessSafeRedirectPolicy);
    if (!m_user.isEmpty() || !m_password.isEmpty())
        req.setRawHeader("Authorization", basicAuthorization(m_user, m_password));
    req.setTransferTimeout(8000);

    m_reply = m_nam->get(req);
    connect(m_reply, &QNetworkReply::readyRead, this, &NetworkStreamFrameSource::onReadyRead);
    connect(m_reply, &QNetworkReply::finished, this, &NetworkStreamFrameSource::onReplyFinished);
    connect(m_reply, &QNetworkReply::sslErrors, this,
            [this](const QList<QSslError>& errors) {
        if (m_reply == nullptr)
            return;
        if (m_allowSelfSigned) {
            // Owner's private cameras: the mini-window's opt-in checkbox.
            m_warnedSelfSigned = true;
            m_reply->ignoreSslErrors();
            return;
        }
        QStringList names;
        for (const QSslError& e : errors)
            names << e.errorString();
        m_tlsRefusal = QStringLiteral(
            "TLS certificate rejected by the camera: %1. "
            "Enable \"Accept self-signed certificate\" in the access window, "
            "or use the http:// URL.")
            .arg(names.join(QStringLiteral("; ")));
    });
    setState(Connecting);
}

void NetworkStreamFrameSource::onReadyRead()
{
    if (m_reply == nullptr)
        return;

    // Ladder facts for silentDiagnosis(): the LAST status/type and every
    // body byte, so "no frames" is reported with the transport evidence.
    const int status =
        m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status > 0)
        m_httpStatus = status;
    const QByteArray contentType =
        m_reply->header(QNetworkRequest::ContentTypeHeader).toByteArray();
    if (!contentType.isEmpty())
        m_contentType = contentType;
    if (!m_contentChecked && !contentType.isEmpty()) {
        m_contentChecked = true;
        if (contentType.toLower().contains("multipart")) {
            const QByteArray boundary = boundaryFromContentType(contentType);
            if (!boundary.isEmpty())
                m_parser.setBoundary(boundary);
        } else {
            const int code =
                m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (code >= 200 && code < 300) {
                // A 200 that is not an MJPEG stream: a login page or an
                // error document. Report it instead of waiting forever.
                QNetworkReply* reply = m_reply;
                m_reply = nullptr;
                disconnect(reply, nullptr, this, nullptr);
                reply->abort();
                reply->deleteLater();
                setErrorState(QStringLiteral(
                    "Camera did not return an MJPEG stream (Content-Type: %1).")
                    .arg(QString::fromUtf8(contentType)));
                return;
            }
        }
    }
    if (m_parser.boundary().isEmpty())
        return;

    const QByteArray chunk = m_reply->readAll();
    if (chunk.isEmpty())
        return;
    m_bodyBytes += chunk.size();
    QVector<QByteArray> frames;
    m_parser.feed(chunk, &frames);
    // Live pull source: only the NEWEST frame matters. A slow decoder or a
    // large JPEG makes several frames pile up in one chunk; decoding them
    // all would keep the GUI thread behind forever (a 4K stream froze at
    // one frame). Decode the last one and let the rest go.
    if (frames.size() > 1)
        frames.erase(frames.begin(), frames.end() - 1);
    for (const QByteArray& jpeg : frames) {
        const QImage image = QImage::fromData(jpeg, "JPG");
        if (image.isNull())
            continue;
        acceptFrame(image);
    }
}

void NetworkStreamFrameSource::onReplyFinished()
{
    QNetworkReply* reply = qobject_cast<QNetworkReply*>(sender());
    if (reply == nullptr)
        return;
    if (reply != m_reply) {
        reply->deleteLater();
        return;
    }
    m_reply = nullptr;

    const QNetworkReply::NetworkError err = reply->error();
    const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QString errorText = reply->errorString();
    reply->deleteLater();

    if (m_stopping || !m_open)
        return;

    if (err == QNetworkReply::NoError) {
        // HTTP status was already vetted in onReadyRead for non-multipart
        // replies; a healthy stream that ended is a camera restart.
        scheduleReconnect();
        return;
    }

    if (code == 401 || code == 403) {
        // Wrong login never heals by itself — report at once, no retry.
        setErrorState(QStringLiteral(
            "Camera rejected the credentials (HTTP %1). "
            "Open the access window and check the login and password.")
            .arg(code));
        return;
    }

    if (!m_tlsRefusal.isEmpty()) {
        setErrorState(m_tlsRefusal);   // certificate refusal: terminal
        return;
    }

    m_lastFailure = QStringLiteral("Camera stream error: %1").arg(errorText);
    if (transientError(err)) {
        // A live camera drops sockets routinely (Wi-Fi blips, a
        // single-client phone server, the transfer timeout aborting a
        // quiet stream). Self-heal without a user-facing error — the
        // old give-up after 3 tries killed a working camera for good.
        scheduleReconnect();
        return;
    }
    setErrorState(m_lastFailure);
}

void NetworkStreamFrameSource::scheduleReconnect(bool keepSilent)
{
    if (!m_open || m_stopping)
        return;
    // NEVER gives up: a camera that comes back (or a server that frees
    // its single client slot) must be re-attached. The backoff bounds
    // the retry rate, not the retry count.
    ++m_attempts;
    m_parser.reset();
    m_contentChecked = false;
    m_tlsRefusal.clear();   // a fresh attempt re-evaluates the certificate
    // A diagnosed Silent state is the honest one to show while the
    // retries run behind it; only an undiagnosed drop goes back to
    // "Connecting" (found-but-silent must stay
    // distinct from a dead link).
    if (!keepSilent)
        setState(Connecting);
    m_retryTimer->start(reconnectDelayMs(m_attempts));
}

// First-frame watchdog: fired m_firstFrameTimeoutMs after a connect
// attempt if no decoded frame arrived. Builds the ladder diagnosis, tells
// the user ONCE per open(), then drops the held-open reply so the
// reconnect ladder is not blocked by a socket that never finishes.
void NetworkStreamFrameSource::armFrameWatchdog()
{
    if (m_frameWatchdog == nullptr)
        return;
    m_frameWatchdog->start(m_firstFrameTimeoutMs);
}

void NetworkStreamFrameSource::onFrameWatchdog()
{
    if (!m_open || m_stopping)
        return;
    if (m_openStartMs <= 0)
        m_openStartMs = monoMsNow();
    // Header-only responses do not always raise readyRead (the reply
    // stays "downloading" with an empty body), so the ladder facts are
    // refreshed HERE from the live reply: the status is known even when
    // no body byte ever arrived.
    if (m_reply != nullptr) {
        const int status =
            m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status > 0)
            m_httpStatus = status;
        const QByteArray contentType =
            m_reply->header(QNetworkRequest::ContentTypeHeader).toByteArray();
        if (!contentType.isEmpty())
            m_contentType = contentType;
    }
    const int seconds = int((monoMsNow() - m_openStartMs) / 1000);
    const QString text = silentDiagnosis(m_mode, m_httpStatus, m_contentType,
                                         m_bodyBytes, m_framesSinceOpen,
                                         seconds, m_lastFailure);
    if (!m_silentReported) {
        m_silentReported = true;
        emit streamSilent(text);
    }
    setState(Silent);
    // The transport keeps retrying behind the report. A reply parked on
    // 200 OK with no body would otherwise sit until the 8 s transfer
    // timeout — the exact state that shows as a never-ending
    // NO SIGNAL.
    if (m_reply != nullptr) {
        QNetworkReply* reply = m_reply;
        m_reply = nullptr;
        disconnect(reply, nullptr, this, nullptr);
        reply->abort();
        reply->deleteLater();
        scheduleReconnect(true);
    }
}

QString NetworkStreamFrameSource::silentDiagnosis(Mode mode, int httpStatus,
                                                  const QByteArray& contentType,
                                                  int bodyBytes, int frames,
                                                  int seconds,
                                                  const QString& lastError)
{
    QString ladder;
    if (mode == Rtsp) {
        ladder = QStringLiteral("RTSP: %1 frame(s) in %2 s")
                     .arg(frames).arg(seconds);
    } else if (httpStatus <= 0) {
        ladder = QStringLiteral(
            "socket opened, no HTTP status, %1 body bytes, %2 frames in %3 s")
                     .arg(bodyBytes).arg(frames).arg(seconds);
    } else {
        ladder = QStringLiteral("HTTP %1, %2 body bytes, %3 frames in %4 s")
                     .arg(httpStatus).arg(bodyBytes).arg(frames).arg(seconds);
        if (!contentType.isEmpty())
            ladder += QStringLiteral(" (Content-Type: %1)")
                          .arg(QString::fromUtf8(contentType));
    }
    if (!lastError.isEmpty())
        ladder += QStringLiteral("; last transport error: %1").arg(lastError);
    return QStringLiteral(
        "Camera found and reachable, but it is not sending video. "
        "Transport check: %1. The link is healthy — the camera-side "
        "streamer is paused or busy. Restart streaming in the camera app "
        "(or power-cycle the camera), then start the source again.")
        .arg(ladder);
}

void NetworkStreamFrameSource::acceptFrame(const QImage& image, qint64 arrivalMs)
{
    const QImage rgb = image.convertToFormat(QImage::Format_RGB32);
    if (rgb.isNull())
        return;
    const QSize newSize = rgb.size();
    bool sizeChanged = false;
    {
        QMutexLocker lock(&m_mutex);
        m_latest = rgb;
        m_latestCaptureMs = arrivalMs > 0 ? arrivalMs : monoMsNow();
        ++m_frameSeq;
        if (m_size != newSize) {
            m_size = newSize;
            sizeChanged = true;
        }
    }
    if (sizeChanged)
        emit videoSizeChanged(newSize);
    // A frame proves the camera is back: the NEXT drop starts its
    // backoff from scratch instead of inheriting the earlier streak
    // (the old counter only reset in open(), so a long-lived stream
    // died on its fourth lifetime blip).
    m_attempts = 0;
    m_lastFailure.clear();
    ++m_framesSinceOpen;
    if (m_frameWatchdog != nullptr && m_frameWatchdog->isActive())
        m_frameWatchdog->stop();   // video flows: not "silent"
    if (m_state != Streaming)
        setState(Streaming);
}

// ------------------------------------------------------------------ //
// RTSP(S) path — QMediaPlayer + QVideoSink
// ------------------------------------------------------------------ //

void NetworkStreamFrameSource::startRtsp()
{
#ifdef EVISION_HAS_GSTREAMER
    // Linux: own pipeline, no QMediaPlayer (no eager GstDeviceMonitor, no
    // CSI/libcamera race, no GStreamer-CRITICAL flood). Credentials ride
    // as rtspsrc properties, so the URL keeps them only for logging.
    if (m_gst == nullptr) {
        m_gst = new GstRtspFrameSource(this);
        connect(m_gst, &GstRtspFrameSource::streamError, this,
                [this](const QString& text) {
            if (m_stopping || !m_open)
                return;
            QString hint;
            if (m_url.scheme().compare(QLatin1String("rtsps"), Qt::CaseInsensitive) == 0)
                hint = QStringLiteral(
                    " If the camera uses a self-signed certificate, "
                    "use its https://…/video/mjpeg URL instead.");
            setErrorState(QStringLiteral("%1.%2")
                              .arg(text.isEmpty() ? QStringLiteral("RTSP stream failed")
                                                  : text,
                                   hint));
        });
        connect(m_gst, &GstRtspFrameSource::videoSizeChanged, this,
                &NetworkStreamFrameSource::videoSizeChanged);
        connect(m_gst, &GstRtspFrameSource::endOfStream, this, [this] {
            if (m_stopping || !m_open)
                return;
            m_lastFailure = QStringLiteral("RTSP stream ended.");
            scheduleReconnect();
        });
    }
    m_gst->setCredentials(m_user, m_password);
    m_gst->setAllowSelfSigned(m_allowSelfSigned);
    if (!m_gst->open(m_spec.isEmpty() ? displayUrl() : m_spec)) {
        setErrorState(QStringLiteral("RTSP stream could not be started (%1).")
                          .arg(displayUrl()));
        return;
    }
    setState(Connecting);
    return;
#elif defined(EVISION_HAS_MULTIMEDIA)
    if (m_player == nullptr) {
        m_player = new QMediaPlayer(this);
        m_sink = new QVideoSink(m_player);
        m_player->setVideoSink(m_sink);
        connect(m_sink, &QVideoSink::videoFrameChanged, this,
                &NetworkStreamFrameSource::onVideoFrame);
        connect(m_player, &QMediaPlayer::errorOccurred, this,
                [this](QMediaPlayer::Error, const QString& text) {
            if (m_stopping || !m_open)
                return;
            QString hint;
            if (m_url.scheme().compare(QLatin1String("rtsps"), Qt::CaseInsensitive) == 0)
                hint = QStringLiteral(
                    " If the camera uses a self-signed certificate, "
                    "use its https://…/video/mjpeg URL instead.");
            setErrorState(QStringLiteral("RTSP playback error: %1.%2")
                              .arg(text.isEmpty() ? QStringLiteral("unknown decoder error")
                                                  : text,
                                   hint));
        });
        connect(m_player, &QMediaPlayer::mediaStatusChanged, this,
                [this](QMediaPlayer::MediaStatus status) {
            using MS = QMediaPlayer::MediaStatus;
            if (status == MS::InvalidMedia && m_open && !m_stopping) {
                setErrorState(QStringLiteral(
                    "Camera did not accept the RTSP stream (%1).")
                    .arg(displayUrl()));
            }
            if (status == MS::EndOfMedia && m_open && !m_stopping) {
                m_lastFailure = QStringLiteral("RTSP stream ended.");
                scheduleReconnect();
            }
        });
    }
    m_player->setSource(m_url);   // userinfo carries the credentials
    m_player->play();
    setState(Connecting);
#endif
}

void NetworkStreamFrameSource::stopRtsp()
{
#ifdef EVISION_HAS_GSTREAMER
    if (m_gst != nullptr)
        m_gst->close();
#elif defined(EVISION_HAS_MULTIMEDIA)
    if (m_player != nullptr) {
        m_player->stop();
        m_player->setSource(QUrl());
    }
#endif
}

void NetworkStreamFrameSource::onVideoFrame(const QVideoFrame& frame)
{
#ifdef EVISION_HAS_MULTIMEDIA
    if (!frame.isValid())
        return;
    // Store refcounted, UNCONVERTED: toImage() inside videoFrameChanged
    // tears the GStreamer pipeline down on Qt 6.4.2 (the VideoFileFrameSource
    // pending-frame rule) — the conversion runs in grabFrame().
    QMutexLocker lock(&m_mutex);
    if (m_pending == nullptr)
        m_pending = new QVideoFrame;
    *m_pending = frame;
    m_pendingArrivalMs = monoMsNow();
#else
    Q_UNUSED(frame);
#endif
}

Frame NetworkStreamFrameSource::grabFrame()
{
    Frame f;
#ifdef EVISION_HAS_GSTREAMER
    if (m_mode == Rtsp && m_gst != nullptr) {
        // The GStreamer source hands out one frame per decoded sample;
        // feed it through acceptFrame() so sequence/watchdog/state stay
        // identical to the MJPEG path.
        const Frame gst = m_gst->grabFrame();
        if (gst.valid && !gst.image.isNull())
            acceptFrame(gst.image, gst.captureMs);
    }
#elif defined(EVISION_HAS_MULTIMEDIA)
    if (m_mode == Rtsp) {
        QVideoFrame pending;
        qint64 arrivalMs = 0;
        {
            QMutexLocker lock(&m_mutex);
            if (m_pending != nullptr && m_pending->isValid()) {
                pending = *m_pending;
                arrivalMs = m_pendingArrivalMs;
                *m_pending = QVideoFrame();
            }
        }
        if (pending.isValid()) {
            const QImage image = pending.toImage();
            if (!image.isNull())
                acceptFrame(image, arrivalMs);
        }
    }
#endif
    QMutexLocker lock(&m_mutex);
    if (m_latest.isNull())
        return f;   // nothing decoded yet
    f.image = m_latest;
    f.valid = true;
    f.sequence = m_frameSeq;
    f.timestampMs = m_latestCaptureMs;
    f.captureMs = m_latestCaptureMs;
    f.convertedMs = m_latestCaptureMs;
    f.deliveredMs = monoMsNow();
    return f;
}

// ------------------------------------------------------------------ //
// State reporting
// ------------------------------------------------------------------ //

void NetworkStreamFrameSource::setState(State s)
{
    if (m_state == s)
        return;
    m_state = s;
    emit stateChanged(int(s));
}

void NetworkStreamFrameSource::setErrorState(const QString& text)
{
    // One popup per failure: the decoder and the media status often report
    // the same refusal, and the demo layer must not stack dialogs.
    if (m_state == Error && m_error == text)
        return;
    m_error = text;
    m_lastFailure = text;
    setState(Error);
    emit streamError(text);
}

} // namespace evision
