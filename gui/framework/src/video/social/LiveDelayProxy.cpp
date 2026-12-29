#include "LiveDelayProxy.h"

#include <QEventLoop>
#include <QHostAddress>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QMutex>
#include <QMutexLocker>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QTimer>
#include <QUrl>

#include <chrono>
#include <cstdio>
#include <functional>
#include <memory>

namespace evision::social {

namespace detail {

qint64 ParsedPlaylist::totalMs() const
{
    qint64 total = 0;
    for (const PlaylistSegment& seg : segments)
        total += seg.durationMs;
    return total;
}

bool parseMediaPlaylist(const QByteArray& text, ParsedPlaylist* out)
{
    ParsedPlaylist parsed;
    qint64 mediaSequence = 0;
    qint64 pendingMs = -1;
    const QList<QByteArray> lines = text.split('\n');
    for (QByteArray line : lines) {
        line = line.trimmed();
        if (line.isEmpty())
            continue;
        if (line.startsWith("#EXT-X-TARGETDURATION:"))
            parsed.targetDuration = line.mid(22).toInt();
        else if (line.startsWith("#EXT-X-MEDIA-SEQUENCE:"))
            mediaSequence = line.mid(22).toLongLong();
        else if (line.startsWith("#EXTINF:")) {
            // "#EXTINF:5.000," — Qt 6 toDouble() rejects the trailing
            // comma, so cut the attribute part first.
            QByteArray dur = line.mid(8);
            const int comma = dur.indexOf(',');
            if (comma >= 0)
                dur.truncate(comma);
            pendingMs = qint64(dur.toDouble() * 1000.0);
        }
        else if (line.startsWith('#'))
            continue;
        else if (pendingMs >= 0) {
            PlaylistSegment seg;
            seg.sequence = mediaSequence + qint64(parsed.segments.size());
            seg.durationMs = pendingMs;
            seg.uri = QString::fromUtf8(line);
            parsed.segments.append(seg);
            pendingMs = -1;
        }
    }
    if (parsed.segments.isEmpty() || parsed.targetDuration <= 0)
        return false;
    // Defensive: an unreadable EXTINF would freeze the window math; fall
    // back to TARGETDURATION for every segment.
    if (parsed.totalMs() <= 0) {
        for (PlaylistSegment& seg : parsed.segments)
            seg.durationMs = qint64(parsed.targetDuration) * 1000;
    }
    if (out != nullptr)
        *out = parsed;
    return true;
}

QByteArray buildDelayedPlaylist(const ParsedPlaylist& playlist, qint64 lagMs,
                                int windowSegments)
{
    if (playlist.segments.isEmpty() || windowSegments <= 0)
        return QByteArray();

    // Shift the "live" edge back by lagMs: walk from the newest segment
    // until the skipped span covers the lag, then publish the window that
    // ENDS there. hlsdemux sees a plain sliding live window.
    int end = playlist.segments.size() - 1;
    qint64 back = 0;
    while (end > 0 && back < lagMs) {
        back += playlist.segments.at(end).durationMs;
        --end;
    }
    const int start = qMax(0, end - (windowSegments - 1));

    QByteArray body = "#EXTM3U\n#EXT-X-VERSION:3\n";
    body += "#EXT-X-TARGETDURATION:";
    body += QByteArray::number(playlist.targetDuration);
    body += "\n#EXT-X-MEDIA-SEQUENCE:";
    body += QByteArray::number(playlist.segments.at(start).sequence);
    body += '\n';
    for (int i = start; i <= end; ++i) {
        const PlaylistSegment& seg = playlist.segments.at(i);
        body += "#EXTINF:";
        body += QByteArray::number(double(seg.durationMs) / 1000.0, 'f', 3);
        body += ",\n";
        body += seg.uri.toUtf8();
        body += '\n';
    }
    return body;
}

} // namespace detail

namespace {

// The proxy must run on a real QThread: in a bare std::thread neither
// QTimer registers ("Timers can only be used with threads started with
// QThread") and the fetch tick silently dies.
class FuncThread final : public QThread {
public:
    explicit FuncThread(std::function<void()> fn) : m_fn(std::move(fn)) {}
protected:
    void run() override { m_fn(); }
private:
    std::function<void()> m_fn;
};

} // namespace

struct LiveDelayProxy::Impl {
    std::unique_ptr<QThread> thread;
    std::atomic<bool> stop{false};
    std::atomic<bool> ready{false};
    std::atomic<qint64> lagMs{60000};
    std::atomic<qint64> windowMs{0};

    QMutex stateMutex;   // guards sourceUrl, serveUrl, parsed
    QString sourceUrl;
    QString serveUrl;
    detail::ParsedPlaylist parsed;
};

LiveDelayProxy::LiveDelayProxy()
    : m_impl(std::make_unique<Impl>())
{
}

LiveDelayProxy::~LiveDelayProxy()
{
    stop();
}

void LiveDelayProxy::start()
{
    if (m_impl->thread && m_impl->thread->isRunning())
        return;
    if (m_impl->thread) {
        m_impl->thread->wait();
        m_impl->thread.reset();
    }
    m_impl->stop.store(false);
    m_impl->thread = std::make_unique<FuncThread>([this] { run(); });
    m_impl->thread->start();
}

void LiveDelayProxy::stop()
{
    m_impl->stop.store(true);
    if (m_impl->thread) {
        if (m_impl->thread->isRunning())
            m_impl->thread->wait();
        m_impl->thread.reset();
    }
}

bool LiveDelayProxy::isRunning() const
{
    return m_impl->thread && m_impl->thread->isRunning()
        && !m_impl->stop.load();
}

QString LiveDelayProxy::url() const
{
    QMutexLocker lock(&m_impl->stateMutex);
    return m_impl->serveUrl;
}

bool LiveDelayProxy::ready() const
{
    return m_impl->ready.load();
}

void LiveDelayProxy::setSourceUrl(const QString& variantUrl)
{
    QMutexLocker lock(&m_impl->stateMutex);
    m_impl->sourceUrl = variantUrl;
}

void LiveDelayProxy::setLagMs(qint64 lagMs)
{
    m_impl->lagMs.store(qMax<qint64>(0, lagMs));
}

qint64 LiveDelayProxy::lagMs() const
{
    return m_impl->lagMs.load();
}

qint64 LiveDelayProxy::playlistWindowMs() const
{
    return m_impl->windowMs.load();
}

void LiveDelayProxy::run()
{
    // This thread is the proxy's whole event world: one server, one
    // fetcher, one loop. Nothing is shared with the GUI except the atomics
    // and two mutex-guarded strings.
    QNetworkAccessManager nam;
    QTcpServer server;
    if (!server.listen(QHostAddress::LocalHost, 0)) {
        std::fprintf(stderr, "[SOCIAL] delay proxy: listen failed: %s\n",
                     qPrintable(server.errorString()));
        m_impl->stop.store(true);
        return;
    }
    {
        QMutexLocker lock(&m_impl->stateMutex);
        m_impl->serveUrl = QStringLiteral("http://127.0.0.1:%1/live.m3u8")
                               .arg(server.serverPort());
    }
    std::fprintf(stderr, "[SOCIAL] delay proxy on %s (lag %lld ms)\n",
                 qPrintable(url()),
                 static_cast<long long>(m_impl->lagMs.load()));

    // One line per state transition, not per 1 s fetch: heartbeat output
    // is banned.
    bool announcedOk = false;
    bool announcedErr = false;
    QNetworkReply* inflight = nullptr;
    const auto fetch = [this, &nam, &inflight, &announcedOk, &announcedErr] {
        if (inflight != nullptr)
            return;
        QString src;
        {
            QMutexLocker lock(&m_impl->stateMutex);
            src = m_impl->sourceUrl;
        }
        if (src.isEmpty())
            return;
        QNetworkRequest request{QUrl(src)};
        // The live media playlist is ~3.4 MB uncompressed (gzip ~25 KB on
        // the wire); a slow uplink can exceed the old 10 s budget.
        request.setTransferTimeout(20000);
        inflight = nam.get(request);
        QObject::connect(inflight, &QNetworkReply::finished, &nam,
                         [this, &inflight, &announcedOk, &announcedErr] {
            QNetworkReply* reply = inflight;
            inflight = nullptr;
            detail::ParsedPlaylist parsed;
            // A timed-out reply is closed; reading it spams
            // "QIODevice::read: device not open".
            const bool ok = reply->error() == QNetworkReply::NoError
                && reply->isOpen()
                && detail::parseMediaPlaylist(reply->readAll(), &parsed);
            if (ok) {
                {
                    QMutexLocker lock(&m_impl->stateMutex);
                    m_impl->parsed = parsed;
                }
                m_impl->windowMs.store(parsed.totalMs());
                m_impl->ready.store(true);
                if (!announcedOk) {
                    announcedOk = true;
                    announcedErr = false;
                    std::fprintf(stderr,
                                 "[SOCIAL] delay proxy: playlist %d segs, "
                                 "window %lld ms\n",
                                 int(parsed.segments.size()),
                                 static_cast<long long>(parsed.totalMs()));
                }
            } else if (!announcedErr) {
                announcedErr = true;
                announcedOk = false;
                std::fprintf(stderr,
                             "[SOCIAL] delay proxy: fetch failed: %s\n",
                             qPrintable(reply->errorString()));
            }
            reply->deleteLater();
        });
    };

    QObject::connect(&server, &QTcpServer::newConnection, &server, [this, &server] {
        while (QTcpSocket* socket = server.nextPendingConnection()) {
            auto buffer = std::make_shared<QByteArray>();
            QObject::connect(socket, &QTcpSocket::readyRead, socket,
                             [this, socket, buffer] {
                buffer->append(socket->readAll());
                // A plain GET request ends with the empty line; anything
                // else (a client that sent nothing yet) waits for more.
                if (!buffer->contains("\r\n\r\n") && buffer->size() < 8192)
                    return;
                detail::ParsedPlaylist parsed;
                {
                    QMutexLocker lock(&m_impl->stateMutex);
                    parsed = m_impl->parsed;
                }
                const QByteArray body = detail::buildDelayedPlaylist(
                    parsed, m_impl->lagMs.load());
                QByteArray response;
                if (body.isEmpty()) {
                    response =
                        "HTTP/1.1 503 Service Unavailable\r\n"
                        "Content-Length: 0\r\nConnection: close\r\n\r\n";
                } else {
                    response = "HTTP/1.1 200 OK\r\n"
                               "Content-Type: application/vnd.apple.mpegurl\r\n"
                               "Content-Length: ";
                    response += QByteArray::number(body.size());
                    response += "\r\nConnection: close\r\n\r\n";
                    response += body;
                }
                socket->write(response);
                socket->flush();
                socket->disconnectFromHost();
            });
            QObject::connect(socket, &QTcpSocket::disconnected, socket,
                             &QObject::deleteLater);
        }
    });

    // 1 s ticks: the first fetch after a fresh URL arrives must happen
    // within a session's startup wait, and the served edge stays close to
    // the signed playlist's real edge.
    QTimer fetchTimer;
    fetchTimer.setInterval(1000);
    QObject::connect(&fetchTimer, &QTimer::timeout, &fetchTimer, fetch);
    fetchTimer.start();
    fetch();   // do not wait 5 s for the first playlist

    // The loop has to wake up eventually to notice stop(); a light timer
    // is the simplest reliable way.
    QEventLoop loop;
    QTimer stopTimer;
    stopTimer.setInterval(250);
    QObject::connect(&stopTimer, &QTimer::timeout, &loop,
                     [this, &loop] {
        if (m_impl->stop.load())
            loop.quit();
    });
    stopTimer.start();
    loop.exec();

    fetchTimer.stop();
    server.close();
    std::fprintf(stderr, "[SOCIAL] delay proxy stopped\n");
}

} // namespace evision::social
