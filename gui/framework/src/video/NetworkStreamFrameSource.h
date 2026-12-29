#pragma once

#include <QByteArray>
#include <QImage>
#include <QMutex>
#include <QNetworkReply>   // transientError(): the NetworkError enum, by value
#include <QSize>
#include <QString>
#include <QUrl>
#include <QVector>

#include "core/FrameSource.h"

class QNetworkAccessManager;
class QTimer;
class QMediaPlayer;
class QVideoSink;
class QVideoFrame;

namespace evision {

class GstRtspFrameSource;

// ------------------------------------------------------------------ #
// MjpegMultipartParser — the multipart/x-mixed-replace splitter used by
// the HTTP(S) camera path. Public (not a nested detail) so the headless
// tests can feed it byte-by-byte: a real camera splits the stream at
// arbitrary positions, including inside the boundary and the headers.
//
// Input: raw body bytes in arrival order. Output: complete JPEG payloads.
// Frame layout handled here:
//   --boundary CRLF
//   Content-Type: image/jpeg CRLF
//   Content-Length: N CRLF            (optional)
//   CRLF
//   N JPEG bytes
// Every state survives across feeds; nothing is re-scanned twice.
// ------------------------------------------------------------------ #
class MjpegMultipartParser
{
public:
    enum class Stage { SearchBoundary, Headers, PayloadLength, PayloadToBoundary };

    // `boundary` is the token as announced in Content-Type, with or
    // without the leading "--" and any surrounding quotes.
    void setBoundary(const QByteArray& boundary);
    QByteArray boundary() const { return m_boundary; }
    void reset();

    // Appends `data` and extracts every COMPLETE frame into `out`.
    // A payload larger than maxPayloadBytes is treated as desync: the
    // parser drops it and hunts for the next boundary instead of
    // buffering forever (a broken camera must not grow our RAM).
    void feed(const QByteArray& data, QVector<QByteArray>* out);

    static constexpr int maxPayloadBytes = 8 * 1024 * 1024;
    static constexpr int maxHeaderBytes = 64 * 1024;
    static constexpr int maxPendingBytes = 16 * 1024 * 1024;

private:
    void parseHeaders();
    QByteArray m_boundary;          // without "--"
    QByteArray m_buf;               // unconsumed body bytes
    Stage m_stage = Stage::SearchBoundary;
    int m_need = 0;                 // PayloadLength: bytes still expected
    int m_skipped = 0;              // payloads dropped on desync (tests)
};

// ------------------------------------------------------------------ #
// NetworkStreamFrameSource — a LIVE network camera as a FrameSource.
// Same pull contract as the other sources: VideoView calls grabFrame()
// from its 33 ms timer; several views share this one object.
//
// Two transports, chosen by the URL scheme (Source Selector + Video
// window):
//   http:// https://  MJPEG via QNetworkAccessManager (Qt Network).
//                     Works on every target, Qt Multimedia not needed;
//                     Basic auth + an opt-in self-signed certificate
//                     (private cameras) are first-class.
//   rtsp:// rtsps://  H.264 via QMediaPlayer/QVideoSink, guarded by
//                     EVISION_HAS_MULTIMEDIA (Windows 6.10/FFmpeg now,
//                     GStreamer on the board later). Credentials ride
//                     in the URL userinfo. A TLS refusal is reported
//                     with the https-MJPEG fallback hint — the RTSP TLS
//                     policy itself stays open (D-034).
//
// open() is asynchronous for both transports: it returns as soon as
// the attempt has started; the outcome arrives as stateChanged()/
// streamError(). A live camera drops sockets routinely (Wi-Fi blips,
// single-client phone servers, the 8 s transfer timeout aborting a
// quiet stream), so the reconnect NEVER gives up for transient network
// errors: bounded backoff 2 s x3, then 4, 8, 10 s (a lost camera stream
// must self-heal). Only decisions
// that cannot heal by themselves are terminal: auth refusal (401/403),
// a TLS certificate rejection, and a 200 that is not an MJPEG stream.
// ------------------------------------------------------------------ #
class NetworkStreamFrameSource : public FrameSource {
    Q_OBJECT
public:
    // Silent: the camera answered (TCP, TLS and HTTP all reached) but not a
    // single video frame arrived inside the first-frame window. This is the
    // "found but not streaming" state, distinct from a dead link: the
    // transport works, the camera-side streamer is paused/busy — restart
    // streaming on the phone.
    enum State { Stopped = 0, Connecting, Streaming, Error, Silent };
    enum Mode { Mjpeg = 0, Rtsp };

    explicit NetworkStreamFrameSource(QObject* parent = nullptr);
    ~NetworkStreamFrameSource() override;

    // --- static seams (unit-tested, no network) ---------------------
    // Full URL with the credentials folded in (QUrl encodes them).
    static QUrl buildStreamUrl(const QString& url, const QString& user,
                               const QString& password);
    static QByteArray basicAuthorization(const QString& user,
                                         const QString& password);
    // Stable per-camera storage key: "host_port" (default port by scheme
    // when the URL omits one).
    static QString hostKey(const QString& url);
    // Boundary token from a Content-Type header ("--x" -> "x").
    static QByteArray boundaryFromContentType(const QByteArray& contentType);
    // A reply error that a reconnect can heal: socket resets, timeouts,
    // the 8 s transfer-timeout abort (OperationCanceledError — the
    // "Operation canceled" seen at 5..10 s), remote close and
    // TLS-ish transport hiccups. Grows the retry class, never shrinks
    // it: an error left out here kills a live camera for good.
    static bool transientError(QNetworkReply::NetworkError e);
    // Backoff before reconnect attempt N (1-based): 2 s x3, 4, 8, 10 s.
    static int reconnectDelayMs(int attempt);
    // The "found but silent" report: built from the ladder facts (HTTP
    // status, Content-Type, body bytes, decoded frames), never guessed.
    // Pure — unit-tested without any network.
    static QString silentDiagnosis(Mode mode, int httpStatus,
                                   const QByteArray& contentType,
                                   int bodyBytes, int frames, int seconds,
                                   const QString& lastError);

    // spec = a full camera URL. Empty = keep the current stream (the
    // view-binding no-op, same rule as the file sources).
    bool open(const QString& spec = QString()) override;
    void close() override;
    Frame grabFrame() override;

    void setCredentials(const QString& user, const QString& password);
    void setAllowSelfSigned(bool on) { m_allowSelfSigned = on; }
    bool allowSelfSigned() const { return m_allowSelfSigned; }
    // Test seam: shorten the first-frame window (6 s in the field).
    void setFirstFrameTimeoutMs(int ms) { m_firstFrameTimeoutMs = ms; }

    bool isOpen() const { return m_open; }
    Mode mode() const { return m_mode; }
    State state() const { return m_state; }
    QString lastError() const { return m_error; }
    // URL safe for logs/UI (no password).
    QString displayUrl() const;
    // The spec the stream was opened with (the tree's leaf identity).
    QString sourceUrl() const { return m_spec; }
    QSize videoSize() const;

signals:
    void stateChanged(int state);        // State
    void streamError(const QString& text);
    // Emitted once per open() when the first-frame watchdog fires: the
    // camera is reachable but silent. Carries the ladder diagnosis and the
    // remedy — the transport keeps retrying behind it.
    void streamSilent(const QString& diagnosis);
    void videoSizeChanged(QSize size);

private:
    void startStream();
    // keepSilent: the caller already diagnosed a Silent state — the retry
    // must not overwrite the user-facing "found, no video" with Connecting.
    void scheduleReconnect(bool keepSilent = false);
    void armFrameWatchdog();
    void onFrameWatchdog();
    void setState(State s);
    void setErrorState(const QString& text);
    void onReadyRead();
    void onReplyFinished();
    // arrivalMs = decoder/boundary arrival stamp (0 = now).
    void acceptFrame(const QImage& image, qint64 arrivalMs = 0);
    void startRtsp();
    void stopRtsp();
#ifdef EVISION_HAS_MULTIMEDIA
    void onVideoFrame(const QVideoFrame& frame);
#else
    void onVideoFrame(const QVideoFrame& frame) { Q_UNUSED(frame); }
#endif

    QNetworkAccessManager* m_nam = nullptr;
    QNetworkReply* m_reply = nullptr;
    QTimer* m_retryTimer = nullptr;
    QMediaPlayer* m_player = nullptr;
    QVideoSink* m_sink = nullptr;
    // Linux RTSP backend we own (rtspsrc ! decodebin ! appsink): keeps
    // Qt Multimedia — and its eager GstDeviceMonitor that fights V4L2 for
    // the CSI sensor — out of the RTSP path entirely. See
    // GstRtspFrameSource.h for the full root cause.
    // Always declared (no #ifdef): the class layout must be identical in
    // every translation unit, or a consumer compiled without the macro
    // allocates a smaller object and the ctor overruns the stack (ODR).
    GstRtspFrameSource* m_gst = nullptr;
    // First-frame watchdog ("found but silent"): armed on every connect
    // attempt, disarmed by the first decoded frame; a timeout reports the
    // ladder facts once per open() and drops the held-open socket so the
    // reconnect ladder can start.
    QTimer* m_frameWatchdog = nullptr;
    int m_firstFrameTimeoutMs = 6000;
    qint64 m_openStartMs = 0;       // open() monotonic stamp (ladder seconds)
    int m_httpStatus = 0;           // last HTTP status seen (0 = none)
    QByteArray m_contentType;       // last Content-Type seen
    int m_bodyBytes = 0;            // body bytes received since open()
    int m_framesSinceOpen = 0;      // decoded frames since open()
    bool m_silentReported = false;  // streamSilent emitted for this open()

    QUrl m_url;                 // includes credentials
    QString m_spec;             // raw spec from open()
    QString m_user;
    QString m_password;
    bool m_allowSelfSigned = false;
    bool m_stopping = false;    // close() in progress: no retries/reports
    bool m_open = false;
    bool m_warnedSelfSigned = false;
    bool m_contentChecked = false;   // first chunk's Content-Type inspected
    QString m_lastFailure;           // last transient error text (diagnostics)
    QString m_tlsRefusal;            // sslErrors refusal: terminal, never retried
    Mode m_mode = Mjpeg;
    State m_state = Stopped;
    QString m_error;
    int m_attempts = 0;
    MjpegMultipartParser m_parser;
    QSize m_size;

    mutable QMutex m_mutex;
    QImage m_latest;
    qint64 m_latestCaptureMs = 0;
    quint64 m_frameSeq = 0;
#ifdef EVISION_HAS_MULTIMEDIA
    QVideoFrame* m_pending = nullptr;   // newest decoder frame (RTSP path)
    qint64 m_pendingArrivalMs = 0;
#endif
};

} // namespace evision
