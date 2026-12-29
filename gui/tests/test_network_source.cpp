// ------------------------------------------------------------------ //
// Headless checks for the IP-camera source:
//   - the multipart/x-mixed-replace parser, fed at every chunk split a
//     real socket can produce (boundaries and headers cut in half);
//   - the credential/URL seams (Basic header, per-camera storage key);
//   - the live path: a fake HTTP camera on localhost streams a real JPEG
//     through QNetworkAccessManager, and a 401 ends in streamError/Error;
//   - the self-heal contract (a dropped camera stream used to stop with
//     a "Camera stream lost" error): a dropped socket reconnects, and the
//     source never gives up on transient drops.
// No camera hardware, no Qt Multimedia — the same suite runs on the VM.
// ------------------------------------------------------------------ //
#include <QtTest>

#include <QBuffer>
#include <QImage>
#include <QNetworkReply>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>

#include "input/HostProbe.h"
#include "video/NetworkStreamFrameSource.h"

using evision::HostProbe;
using evision::HostProbeReport;
using evision::MjpegMultipartParser;
using evision::NetworkStreamFrameSource;

namespace {

QByteArray makeJpeg(const QColor& color = QColor(30, 160, 90))
{
    QImage image(16, 12, QImage::Format_RGB32);
    image.fill(color);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "JPG");
    return bytes;
}

QByteArray frameBlock(const QByteArray& boundary, const QByteArray& payload,
                      bool withLength)
{
    QByteArray out = "--" + boundary + "\r\n"
                     "Content-Type: image/jpeg\r\n";
    if (withLength) {
        out += "Content-Length: " + QByteArray::number(payload.size())
               + "\r\n";
    }
    out += "\r\n" + payload + "\r\n";
    return out;
}

} // namespace

class NetworkSourceTests : public QObject {
    Q_OBJECT

private slots:
    void boundaryFromContentType();
    void basicAuthorization();
    void buildStreamUrl();
    void hostKey();
    void parserSingleFeed();
    void parserByteByByte();
    void parserWithoutContentLength();
    void parserGarbagePrefix();
    void parserRecoversAfterOverflow();
    void unsupportedScheme();
    void http401ReportsStreamError();
    void httpMjpegStreamsFrames();
    void transientClassification();
    void reconnectsAfterDrop();
    void neverGivesUpOnDrops();
    void silentDiagnosisFacts();
    void silentWhenBodyIsEmpty();
    void hostProbeReportTwoParts();
    void hostProbeReportNoOpenPorts();
};

void NetworkSourceTests::boundaryFromContentType()
{
    QCOMPARE(NetworkStreamFrameSource::boundaryFromContentType(
                 "multipart/x-mixed-replace; boundary=myboundary"),
             QByteArray("myboundary"));
    QCOMPARE(NetworkStreamFrameSource::boundaryFromContentType(
                 "multipart/x-mixed-replace;boundary=--frame"),
             QByteArray("frame"));
    QCOMPARE(NetworkStreamFrameSource::boundaryFromContentType(
                 "multipart/x-mixed-replace; boundary=\"quoted\""),
             QByteArray("quoted"));
    QVERIFY(NetworkStreamFrameSource::boundaryFromContentType(
                "image/jpeg").isEmpty());
}

void NetworkSourceTests::basicAuthorization()
{
    // RFC 7617: base64(user ":" password).
    QCOMPARE(NetworkStreamFrameSource::basicAuthorization("user", "pass"),
             QByteArray("Basic dXNlcjpwYXNz"));
}

void NetworkSourceTests::buildStreamUrl()
{
    const QUrl u = NetworkStreamFrameSource::buildStreamUrl(
        "rtsp://192.168.1.10:8554/live", "te st", "p@ss:word");
    QCOMPARE(u.host(), QStringLiteral("192.168.1.10"));
    QCOMPARE(u.port(), 8554);
    // QUrl decodes the percent-encoding back, so the credentials survive
    // the round trip (the encoder is the URL itself).
    QCOMPARE(u.userName(), QStringLiteral("te st"));
    QCOMPARE(u.password(), QStringLiteral("p@ss:word"));
    QVERIFY(u.toString().contains(QLatin1Char('%')));
    // Empty credentials keep the URL's own userinfo untouched.
    const QUrl keep = NetworkStreamFrameSource::buildStreamUrl(
        "http://a:b@host:8080/x", QString(), QString());
    QCOMPARE(keep.userName(), QStringLiteral("a"));
    QCOMPARE(keep.password(), QStringLiteral("b"));
}

void NetworkSourceTests::hostKey()
{
    QCOMPARE(NetworkStreamFrameSource::hostKey("http://host/x"),
             QStringLiteral("host_80"));
    QCOMPARE(NetworkStreamFrameSource::hostKey("https://host/x"),
             QStringLiteral("host_443"));
    QCOMPARE(NetworkStreamFrameSource::hostKey("rtsp://host/live"),
             QStringLiteral("host_554"));
    QCOMPARE(NetworkStreamFrameSource::hostKey("rtsps://host/live"),
             QStringLiteral("host_322"));
    QCOMPARE(NetworkStreamFrameSource::hostKey("https://host:4444/video/mjpeg"),
             QStringLiteral("host_4444"));
}

void NetworkSourceTests::parserSingleFeed()
{
    MjpegMultipartParser parser;
    parser.setBoundary("myboundary");
    QVERIFY(parser.boundary() == QByteArray("myboundary"));

    const QByteArray a = makeJpeg(Qt::red);
    const QByteArray b = makeJpeg(Qt::blue);
    const QByteArray stream = frameBlock("myboundary", a, true)
                              + frameBlock("myboundary", b, true);
    QVector<QByteArray> frames;
    parser.feed(stream, &frames);
    QCOMPARE(frames.size(), 2);
    QCOMPARE(frames.at(0), a);
    QCOMPARE(frames.at(1), b);
}

void NetworkSourceTests::parserByteByByte()
{
    // The camera's TCP splits land ANYWHERE: boundary, headers, payload.
    // Feeding one byte at a time is the worst-case split.
    MjpegMultipartParser parser;
    parser.setBoundary("--cam");

    const QByteArray a = makeJpeg(Qt::green);
    const QByteArray b = makeJpeg(Qt::yellow);
    const QByteArray stream = frameBlock("--cam", a, true)
                              + frameBlock("--cam", b, true);
    QVector<QByteArray> frames;
    for (char byte : stream) {
        const QByteArray one(1, byte);
        parser.feed(one, &frames);
    }
    QCOMPARE(frames.size(), 2);
    QCOMPARE(frames.at(0), a);
    QCOMPARE(frames.at(1), b);
}

void NetworkSourceTests::parserWithoutContentLength()
{
    // Some cameras omit Content-Length; the next boundary terminates.
    MjpegMultipartParser parser;
    parser.setBoundary("b");
    const QByteArray a = makeJpeg(Qt::magenta);
    // Without Content-Length a payload ends only where the NEXT boundary
    // starts, so the stream needs a terminator after the last frame.
    const QByteArray stream = frameBlock("b", a, false)
                              + frameBlock("b", a, false)
                              + "--b--\r\n";
    QVector<QByteArray> frames;
    // Split in the middle of the first payload, too.
    parser.feed(stream.left(stream.size() / 3), &frames);
    parser.feed(stream.mid(stream.size() / 3), &frames);
    QCOMPARE(frames.size(), 2);
    QCOMPARE(frames.at(0), a);
    QCOMPARE(frames.at(1), a);
}

void NetworkSourceTests::parserGarbagePrefix()
{
    // A preamble before the first boundary must not confuse the parser.
    MjpegMultipartParser parser;
    parser.setBoundary("x");
    const QByteArray a = makeJpeg();
    QVector<QByteArray> frames;
    parser.feed("this is not part of the stream\r\n", &frames);
    parser.feed(frameBlock("x", a, true), &frames);
    QCOMPARE(frames.size(), 1);
    QCOMPARE(frames.at(0), a);
}

void NetworkSourceTests::parserRecoversAfterOverflow()
{
    // A camera that streams garbage without a boundary must not grow the
    // buffer forever: past maxPayloadBytes the parser drops and hunts
    // again, and a later good frame still arrives.
    MjpegMultipartParser parser;
    parser.setBoundary("y");
    QVector<QByteArray> frames;
    parser.feed("--y\r\nContent-Type: image/jpeg\r\n\r\n", &frames);

    const QByteArray junk(64 * 1024, '\0');
    for (int i = 0; i < (MjpegMultipartParser::maxPayloadBytes / junk.size()) + 2;
         ++i) {
        parser.feed(junk, &frames);
    }
    QCOMPARE(frames.size(), 0);

    const QByteArray good = makeJpeg();
    parser.feed(frameBlock("y", good, true), &frames);
    QCOMPARE(frames.size(), 1);
    QCOMPARE(frames.at(0), good);
}

void NetworkSourceTests::unsupportedScheme()
{
    NetworkStreamFrameSource source;
    QString error;
    QSignalSpy errors(&source, &NetworkStreamFrameSource::streamError);
    QVERIFY(!source.open(QStringLiteral("ftp://host/file")));
    QCOMPARE(errors.count(), 1);
    QVERIFY(source.lastError().contains(QStringLiteral("scheme")));
}

void NetworkSourceTests::http401ReportsStreamError()
{
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&server] {
        QTcpSocket* socket = server.nextPendingConnection();
        QObject::connect(socket, &QTcpSocket::readyRead, socket, [socket] {
            socket->readAll();
            socket->write("HTTP/1.1 401 Unauthorized\r\n"
                          "Content-Type: text/plain\r\n"
                          "Content-Length: 0\r\n"
                          "Connection: close\r\n\r\n");
            socket->disconnectFromHost();
        });
        QObject::connect(socket, &QTcpSocket::disconnected, socket,
                         &QObject::deleteLater);
    });

    NetworkStreamFrameSource source;
    QSignalSpy errors(&source, &NetworkStreamFrameSource::streamError);
    QSignalSpy states(&source, &NetworkStreamFrameSource::stateChanged);
    QVERIFY(source.open(QStringLiteral("http://127.0.0.1:%1/video/mjpeg")
                            .arg(server.serverPort())));
    QTRY_VERIFY_WITH_TIMEOUT(errors.count() >= 1, 10000);
    QVERIFY(source.lastError().contains(QStringLiteral("401")));
    QCOMPARE(source.state(), NetworkStreamFrameSource::Error);
    // No reconnect storm on a wrong password: exactly one report.
    QTest::qWait(500);
    QCOMPARE(errors.count(), 1);
}

void NetworkSourceTests::httpMjpegStreamsFrames()
{
    // A live localhost camera: multipart headers + a real JPEG, connection
    // left open like the phone's /video/mjpeg.
    const QByteArray boundary = "myboundary";
    const QByteArray jpeg = makeJpeg();
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    QObject::connect(&server, &QTcpServer::newConnection, &server,
                     [&server, boundary, jpeg] {
        QTcpSocket* socket = server.nextPendingConnection();
        QObject::connect(socket, &QTcpSocket::readyRead, socket,
                         [socket, boundary, jpeg] {
            socket->readAll();
            socket->write("HTTP/1.0 200 OK\r\n"
                          "Content-Type: multipart/x-mixed-replace; "
                          "boundary=" + boundary + "\r\n"
                          "Connection: close\r\n\r\n");
            socket->write(frameBlock(boundary, jpeg, true));
            socket->write(frameBlock(boundary, jpeg, true));
            socket->flush();
        });
        QObject::connect(socket, &QTcpSocket::disconnected, socket,
                         &QObject::deleteLater);
    });

    NetworkStreamFrameSource source;
    QSignalSpy errors(&source, &NetworkStreamFrameSource::streamError);
    QVERIFY(source.open(QStringLiteral("http://127.0.0.1:%1/video/mjpeg")
                            .arg(server.serverPort())));
    evision::Frame frame;
    QTRY_VERIFY_WITH_TIMEOUT((frame = source.grabFrame()).valid, 10000);
    QVERIFY2(errors.isEmpty(),
             qPrintable(errors.isEmpty() ? QString()
                                         : source.lastError()));
    QVERIFY(frame.sequence >= 1);
    QCOMPARE(frame.image.size(), QSize(16, 12));
    QCOMPARE(source.videoSize(), QSize(16, 12));
    QCOMPARE(source.state(), NetworkStreamFrameSource::Streaming);
    // The decoded pixels are the served colour, not a placeholder. JPEG is
    // lossy, so compare with a small per-channel tolerance.
    const QColor got = frame.image.pixelColor(8, 6);
    QVERIFY2(qAbs(got.red() - 30) <= 8 && qAbs(got.green() - 160) <= 8
                 && qAbs(got.blue() - 90) <= 8,
             qPrintable(QStringLiteral("decoded pixel %1 is not the served colour")
                            .arg(got.name())));
    source.close();
    QCOMPARE(source.state(), NetworkStreamFrameSource::Stopped);
}

void NetworkSourceTests::transientClassification()
{
    using E = QNetworkReply::NetworkError;
    // Transient: a reconnect heals them. OperationCanceled is the 8 s
    // transfer timeout — the "Operation canceled" seen at 5..10 s.
    QVERIFY(NetworkStreamFrameSource::transientError(E::OperationCanceledError));
    QVERIFY(NetworkStreamFrameSource::transientError(E::RemoteHostClosedError));
    QVERIFY(NetworkStreamFrameSource::transientError(E::ConnectionRefusedError));
    QVERIFY(NetworkStreamFrameSource::transientError(E::TimeoutError));
    QVERIFY(NetworkStreamFrameSource::transientError(E::HostNotFoundError));
    QVERIFY(NetworkStreamFrameSource::transientError(E::TemporaryNetworkFailureError));
    QVERIFY(NetworkStreamFrameSource::transientError(E::NetworkSessionFailedError));
    // Terminal: a reconnect cannot heal these (auth is handled apart).
    QVERIFY(!NetworkStreamFrameSource::transientError(E::ContentNotFoundError));
    QVERIFY(!NetworkStreamFrameSource::transientError(E::ProtocolUnknownError));
    QVERIFY(!NetworkStreamFrameSource::transientError(E::SslHandshakeFailedError));
    // Backoff: 2 s for the first three, then 4 / 8 / 10 s, capped.
    QCOMPARE(NetworkStreamFrameSource::reconnectDelayMs(1), 2000);
    QCOMPARE(NetworkStreamFrameSource::reconnectDelayMs(3), 2000);
    QCOMPARE(NetworkStreamFrameSource::reconnectDelayMs(4), 4000);
    QCOMPARE(NetworkStreamFrameSource::reconnectDelayMs(5), 8000);
    QCOMPARE(NetworkStreamFrameSource::reconnectDelayMs(6), 10000);
    QCOMPARE(NetworkStreamFrameSource::reconnectDelayMs(100), 10000);
}

void NetworkSourceTests::reconnectsAfterDrop()
{
    // A camera that drops the socket after the first frames: the source
    // must come back by itself and stream again (the phone camera used
    // to die with "Camera stream lost" instead of reconnecting).
    const QByteArray boundary = "myboundary";
    const QByteArray jpeg = makeJpeg();
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    int connections = 0;
    QObject::connect(&server, &QTcpServer::newConnection, &server,
                     [&server, &connections, boundary, jpeg] {
        ++connections;
        const bool drop = connections == 1;
        QTcpSocket* socket = server.nextPendingConnection();
        QObject::connect(socket, &QTcpSocket::readyRead, socket,
                         [socket, boundary, jpeg, drop] {
            socket->readAll();
            socket->write("HTTP/1.0 200 OK\r\n"
                          "Content-Type: multipart/x-mixed-replace; "
                          "boundary=" + boundary + "\r\n"
                          "Connection: close\r\n\r\n");
            socket->write(frameBlock(boundary, jpeg, true));
            socket->flush();
            if (drop) {
                // The blip: the camera hangs up a moment later. The
                // second connection stays open and keeps streaming.
                QTimer::singleShot(30, socket, [socket] {
                    socket->disconnectFromHost();
                });
            }
        });
        QObject::connect(socket, &QTcpSocket::disconnected, socket,
                         &QObject::deleteLater);
    });

    NetworkStreamFrameSource source;
    QSignalSpy errors(&source, &NetworkStreamFrameSource::streamError);
    QVERIFY(source.open(QStringLiteral("http://127.0.0.1:%1/video/mjpeg")
                            .arg(server.serverPort())));
    evision::Frame first;
    QTRY_VERIFY_WITH_TIMEOUT((first = source.grabFrame()).valid, 10000);
    const quint64 firstSeq = first.sequence;

    // The retry lands on the second connection (2 s backoff) and the
    // stream resumes without any user-facing error.
    QTRY_COMPARE_WITH_TIMEOUT(connections, 2, 15000);
    evision::Frame again;
    QTRY_VERIFY_WITH_TIMEOUT((again = source.grabFrame()).valid
                                 && again.sequence > firstSeq, 15000);
    QVERIFY2(errors.isEmpty(),
             qPrintable(errors.isEmpty() ? QString() : source.lastError()));
    QCOMPARE(source.state(), NetworkStreamFrameSource::Streaming);
    source.close();
}

void NetworkSourceTests::neverGivesUpOnDrops()
{
    // Every connection hangs up at once. The old give-up after three
    // retries ("Camera stream lost") is gone: the fifth connect must
    // still happen, and no error is shown for a self-healing source.
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    int connections = 0;
    QObject::connect(&server, &QTcpServer::newConnection, &server,
                     [&server, &connections] {
        ++connections;
        QTcpSocket* socket = server.nextPendingConnection();
        QObject::connect(socket, &QTcpSocket::readyRead, socket,
                         [socket] {
            socket->readAll();
            socket->disconnectFromHost();
        });
        QObject::connect(socket, &QTcpSocket::disconnected, socket,
                         &QObject::deleteLater);
    });

    NetworkStreamFrameSource source;
    QSignalSpy errors(&source, &NetworkStreamFrameSource::streamError);
    QVERIFY(source.open(QStringLiteral("http://127.0.0.1:%1/x")
                            .arg(server.serverPort())));
    // Attempts 1..3 retry after 2 s, the fourth after 4 s -> ~10 s for
    // the fifth connection. Old code stopped at the fourth.
    QTRY_VERIFY_WITH_TIMEOUT(connections >= 5, 30000);
    QVERIFY2(errors.isEmpty(),
             qPrintable(errors.isEmpty() ? QString() : source.lastError()));
    QVERIFY(source.state() != NetworkStreamFrameSource::Error);
    source.close();
}

void NetworkSourceTests::silentDiagnosisFacts()
{
    // The "found but silent" report is built from measurable ladder
    // facts, never guessed (the state used to be undefined — the program
    // sees the camera but cannot connect).
    const QString mjpeg = NetworkStreamFrameSource::silentDiagnosis(
        NetworkStreamFrameSource::Mjpeg, 200,
        "multipart/x-mixed-replace; boundary=x", 0, 0, 6, QString());
    QVERIFY(mjpeg.contains(QLatin1String("HTTP 200")));
    QVERIFY(mjpeg.contains(QLatin1String("0 body bytes")));
    QVERIFY(mjpeg.contains(QLatin1String("0 frames")));
    QVERIFY(mjpeg.contains(QLatin1String("multipart/x-mixed-replace")));
    QVERIFY(mjpeg.contains(QLatin1String("not sending video")));
    QVERIFY(mjpeg.contains(QLatin1String("Restart streaming")));

    // Socket opened, no status line at all.
    const QString bare = NetworkStreamFrameSource::silentDiagnosis(
        NetworkStreamFrameSource::Mjpeg, 0, QByteArray(), 17, 0, 6, QString());
    QVERIFY(bare.contains(QLatin1String("no HTTP status")));
    QVERIFY(bare.contains(QLatin1String("17 body bytes")));

    // RTSP names its own ladder and carries the last transport error.
    const QString rtsp = NetworkStreamFrameSource::silentDiagnosis(
        NetworkStreamFrameSource::Rtsp, 0, QByteArray(), 0, 0, 6,
        QStringLiteral("Connection refused"));
    QVERIFY(rtsp.contains(QLatin1String("RTSP")));
    QVERIFY(rtsp.contains(QLatin1String("Connection refused")));
}

void NetworkSourceTests::silentWhenBodyIsEmpty()
{
    // The known m54 case: 200 OK, multipart Content-Type, ZERO body
    // bytes, the socket held open. The watchdog must report "found, no
    // video" once, keep the transport retrying, and never raise a
    // terminal streamError.
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    int connections = 0;
    QObject::connect(&server, &QTcpServer::newConnection, &server,
                     [&server, &connections] {
        ++connections;
        QTcpSocket* socket = server.nextPendingConnection();
        QObject::connect(socket, &QTcpSocket::readyRead, socket,
                         [socket] {
            socket->readAll();
            socket->write("HTTP/1.1 200 OK\r\n"
                          "Content-Type: multipart/x-mixed-replace; "
                          "boundary=x\r\n\r\n");
            socket->flush();
            // No body: hold the socket exactly like the silent camera.
        });
        QObject::connect(socket, &QTcpSocket::disconnected, socket,
                         &QObject::deleteLater);
    });

    NetworkStreamFrameSource source;
    source.setFirstFrameTimeoutMs(300);
    QSignalSpy silent(&source, &NetworkStreamFrameSource::streamSilent);
    QSignalSpy errors(&source, &NetworkStreamFrameSource::streamError);
    QVERIFY(source.open(QStringLiteral("http://127.0.0.1:%1/video/mjpeg")
                            .arg(server.serverPort())));
    QTRY_VERIFY_WITH_TIMEOUT(silent.count() == 1, 5000);
    QCOMPARE(source.state(), NetworkStreamFrameSource::Silent);
    const QString text = silent.first().first().toString();
    QVERIFY(text.contains(QLatin1String("HTTP 200")));
    QVERIFY(text.contains(QLatin1String("not sending video")));
    // Exactly one report per open(), and the retry ladder continues.
    QTRY_VERIFY_WITH_TIMEOUT(connections >= 2, 8000);
    QCOMPARE(silent.count(), 1);
    QVERIFY2(errors.isEmpty(),
             qPrintable(errors.isEmpty() ? QString() : source.lastError()));
    source.close();
}

// Two-part operator report: (1) "the host answers" is a statement of
// fact — a router may answer for a dead camera; (2) which protocol on
// THIS host answered or did not.
void NetworkSourceTests::hostProbeReportTwoParts()
{
    HostProbeReport report;
    report.host = QStringLiteral("192.168.1.50");
    report.pingAnswered = true;
    report.pingText = QStringLiteral("ICMP echo answered");
    report.probes.append({QStringLiteral("RTSP"), 8554, true,
                          QStringLiteral("TLS OPTIONS RTSP/1.0 200 OK")});
    report.probes.append({QStringLiteral("HTTP"), 80, false,
                          QStringLiteral("TCP closed — HTTP :80 "
                                         "does not answer on this host")});
    report.onvifText = QStringLiteral("No ProbeMatches for this host — "
                                      "ONVIF not detected");

    const QString text = HostProbe::formatReport(report);
    QVERIFY(text.contains(QStringLiteral("Host 192.168.1.50")));
    QVERIFY(text.contains(QStringLiteral("1) Host: answers")));
    QVERIFY(text.contains(QStringLiteral("router/gateway")));
    QVERIFY(text.contains(QStringLiteral("2) Protocols on this host")));
    QVERIFY(text.contains(QStringLiteral("RTSP :8554 — TLS OPTIONS")));
    QVERIFY(text.contains(QStringLiteral("HTTP :80 — TCP closed")));
    QVERIFY(text.contains(QLatin1String("ONVIF :3702")));
    // At least one port answered — do not claim "nothing open".
    QVERIFY(!text.contains(QStringLiteral("no port is open")));
}

void NetworkSourceTests::hostProbeReportNoOpenPorts()
{
    HostProbeReport report;
    report.host = QStringLiteral("10.0.0.9");
    report.pingAnswered = false;
    report.pingText = QStringLiteral("ICMP echo no answer (1 probe, 900 ms)");
    report.probes.append({QStringLiteral("RTSP"), 554, false,
                          QStringLiteral("TCP closed")});
    report.onvifText = QStringLiteral("No ProbeMatches for this host");

    const QString text = HostProbe::formatReport(report);
    QVERIFY(text.contains(QStringLiteral("1) Host: does not answer")));
    QVERIFY(text.contains(QStringLiteral("no port is open")));
}

QTEST_GUILESS_MAIN(NetworkSourceTests)
#include "test_network_source.moc"
