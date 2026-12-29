#include "input/HostProbe.h"

#include "input/OnvifDiscovery.h"

#include <QProcess>
#include <QSslSocket>
#include <QTcpSocket>
#include <QThread>

#include <algorithm>

namespace evision {
namespace {

QString firstLine(const QByteArray& body)
{
    const int nl = body.indexOf('\n');
    return QString::fromLatin1(body.left(nl < 0 ? body.size() : nl)).trimmed();
}

QString rtspProbe(const QString& host, int port, int timeoutMs, bool tls)
{
    if (tls) {
        QSslSocket socket;
        socket.setPeerVerifyMode(QSslSocket::VerifyNone);
        socket.connectToHostEncrypted(host, port);
        if (!socket.waitForEncrypted(timeoutMs)) {
            socket.abort();
            return QStringLiteral("TLS handshake failed");
        }
        socket.write("OPTIONS * RTSP/1.0\r\nCSeq: 1\r\nUser-Agent: evision-probe\r\n\r\n");
        socket.waitForBytesWritten(timeoutMs);
        const QByteArray body =
            socket.waitForReadyRead(timeoutMs) ? socket.readAll() : QByteArray();
        socket.abort();
        const QString line = firstLine(body);
        if (line.startsWith(QLatin1String("RTSP/")))
            return QStringLiteral("TLS OPTIONS %1").arg(line);
        return QStringLiteral("TLS up, no RTSP OPTIONS response");
    }
    QTcpSocket socket;
    socket.connectToHost(host, port);
    if (!socket.waitForConnected(timeoutMs)) {
        socket.abort();
        return QStringLiteral("no TCP connection");
    }
    socket.write("OPTIONS * RTSP/1.0\r\nCSeq: 1\r\nUser-Agent: evision-probe\r\n\r\n");
    socket.waitForBytesWritten(timeoutMs);
    const QByteArray body =
        socket.waitForReadyRead(timeoutMs) ? socket.readAll() : QByteArray();
    socket.abort();
    const QString line = firstLine(body);
    if (line.startsWith(QLatin1String("RTSP/")))
        return QStringLiteral("OPTIONS %1").arg(line);
    return QStringLiteral("TCP open, RTSP OPTIONS silent");
}

QString httpProbe(const QString& host, int port, int timeoutMs, bool tls)
{
    QByteArray request =
        "GET / HTTP/1.0\r\nHost: " + host.toLatin1() + "\r\n"
        "User-Agent: evision-probe\r\n\r\n";
    QTcpSocket plain;
    QSslSocket secure;
    QTcpSocket* socket = &plain;
    if (tls) {
        secure.setPeerVerifyMode(QSslSocket::VerifyNone);
        secure.connectToHostEncrypted(host, port);
        if (!secure.waitForEncrypted(timeoutMs)) {
            secure.abort();
            return QStringLiteral("TLS handshake failed");
        }
        socket = &secure;
    } else {
        plain.connectToHost(host, port);
        if (!plain.waitForConnected(timeoutMs)) {
            plain.abort();
            return QStringLiteral("no TCP connection");
        }
    }
    socket->write(request);
    socket->waitForBytesWritten(timeoutMs);
    const QByteArray body =
        socket->waitForReadyRead(timeoutMs) ? socket->readAll() : QByteArray();
    socket->abort();
    const QString line = firstLine(body);
    if (line.startsWith(QLatin1String("HTTP/")))
        return QStringLiteral("GET -> %1").arg(line.mid(9).trimmed().left(3));
    return QStringLiteral("TCP open, no HTTP response");
}

} // namespace

bool HostProbe::tcpOpen(const QString& host, int port, int timeoutMs)
{
    QTcpSocket socket;
    socket.connectToHost(host, port);
    const bool ok = socket.waitForConnected(timeoutMs);
    socket.abort();
    return ok;
}

HostProbeReport HostProbe::run(const QUrl& url, int timeoutMs)
{
    HostProbeReport report;
    report.host = url.host();
    if (report.host.isEmpty())
        return report;

    // --- Level 1: does the address answer at all? -------------------
    {
        QProcess ping;
        const QStringList pingArgs{
            QStringLiteral("-c"), QStringLiteral("1"),
            QStringLiteral("-W"), QString::number(qMax(1, timeoutMs / 1000)),
            report.host};
        ping.start(QStringLiteral("ping"), pingArgs);
        const bool finished = ping.waitForFinished(qMax(2000, timeoutMs * 2));
        report.pingAnswered = finished && ping.exitStatus() == QProcess::NormalExit
                              && ping.exitCode() == 0;
        const QString out = QString::fromLocal8Bit(ping.readAllStandardOutput())
                                .trimmed().section(QLatin1Char('\n'), -2, -2);
        report.pingText = report.pingAnswered
            ? QStringLiteral("ICMP echo answered%1")
                  .arg(out.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(out.trimmed()))
            : QStringLiteral("ICMP echo no answer (1 probe, %1 ms)")
                  .arg(timeoutMs);
    }

    // --- Level 2: camera protocols on this host ---------------------
    const int urlPort = url.port() > 0 ? url.port() : -1;
    QVector<int> ports;
    const auto addPort = [&ports](int p) {
        if (p > 0 && p < 65536 && !ports.contains(p) && ports.size() < 7)
            ports.append(p);
    };
    addPort(urlPort);
    for (int p : {554, 8554, 80, 443, 8080, 4444})
        addPort(p);

    for (int port : ports) {
        HostProbeReport::Probe probe;
        probe.port = port;
        const bool rtspPort = port == 554 || port == 8554;
        const bool tlsPort = port == 443 || port == 4444;
        probe.name = rtspPort ? QStringLiteral("RTSP")
                              : tlsPort ? QStringLiteral("HTTPS")
                                        : QStringLiteral("HTTP");
        probe.tcpOpen = tcpOpen(report.host, port, timeoutMs);
        if (!probe.tcpOpen) {
            probe.behavior = QStringLiteral("TCP closed — %1 :%2 does not answer on this host")
                                 .arg(probe.name)
                                 .arg(port);
        } else if (rtspPort) {
            QString plain = rtspProbe(report.host, port, timeoutMs, false);
            if (!plain.contains(QLatin1String("OPTIONS ")))
                plain += QStringLiteral("; ") + rtspProbe(report.host, port, timeoutMs, true);
            probe.behavior = plain;
        } else {
            probe.behavior = httpProbe(report.host, port, timeoutMs, tlsPort);
        }
        report.probes.append(probe);
    }

    // ONVIF WS-Discovery: one multicast pass, kept only for this host.
    QString onvifError;
    const QVector<OnvifDevice> devices = OnvifDiscovery::discover(1500, &onvifError);
    bool onvifFound = false;
    for (const OnvifDevice& d : devices)
        if (d.address.compare(report.host, Qt::CaseInsensitive) == 0)
            onvifFound = true;
    if (!onvifError.isEmpty())
        report.onvifText = QStringLiteral("socket error: %1").arg(onvifError);
    else if (onvifFound)
        report.onvifText = QStringLiteral("ProbeMatches for this host — ONVIF responds");
    else
        report.onvifText = QStringLiteral("No ProbeMatches for this host — ONVIF not detected");

    return report;
}

QString HostProbe::formatReport(const HostProbeReport& report)
{
    QStringList lines;
    lines << QStringLiteral("Host %1").arg(report.host);

    // Part 1: a statement of fact, not a verdict about the camera.
    lines << QStringLiteral("1) Host: %1").arg(
        report.pingAnswered
            ? QStringLiteral("answers — %1. This is a host-level fact: a "
                             "router/gateway may answer for a powered-off "
                             "camera.").arg(report.pingText)
            : QStringLiteral("does not answer — %1.").arg(report.pingText));

    // Part 2: which camera protocol on this host did not answer.
    lines << QStringLiteral("2) Protocols on this host:");
    for (const HostProbeReport::Probe& p : report.probes)
        lines << QStringLiteral("   %1 :%2 — %3").arg(p.name).arg(p.port).arg(p.behavior);
    lines << QStringLiteral("   ONVIF :3702 — %1").arg(report.onvifText);

    const bool anyOpen = std::any_of(report.probes.cbegin(), report.probes.cend(),
                                     [](const HostProbeReport::Probe& p) {
        return p.tcpOpen;
    });
    if (!anyOpen)
        lines << QStringLiteral("   Result: no port is open — no camera behavior "
                                "detected on this host.");
    return lines.join(QLatin1Char('\n'));
}

} // namespace evision
