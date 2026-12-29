#include "input/OnvifDiscovery.h"

#include <QElapsedTimer>
#include <QHostAddress>
#include <QUrl>
#include <QUdpSocket>
#include <QUuid>
#include <QVariant>
#include <QXmlStreamReader>

namespace evision {

namespace {
constexpr quint16 kDiscoveryPort = 3702;

// Friendly name/card from the ONVIF scopes: name/ is what users set in
// the camera app, hardware/ is the model — both are URL-encoded.
QString nameFromScopes(const QString& scopes)
{
    const QStringList parts = scopes.simplified().split(QLatin1Char(' '),
                                                        Qt::SkipEmptyParts);
    static const QLatin1String kName("onvif://www.onvif.org/name/");
    static const QLatin1String kHardware("onvif://www.onvif.org/hardware/");
    for (const QLatin1String key : {kName, kHardware}) {
        for (const QString& part : parts) {
            if (part.startsWith(key))
                return QUrl::fromPercentEncoding(
                    part.mid(key.size()).toUtf8());
        }
    }
    return QString();
}
} // namespace

QByteArray OnvifDiscovery::probeMessage()
{
    // Unique per probe: cameras de-duplicate against it, and some
    // ignore a repeated MessageID.
    const QString uuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
    return QStringLiteral(
               "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
               "<e:Envelope"
               " xmlns:e=\"http://www.w3.org/2003/05/soap-envelope\""
               " xmlns:w=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\""
               " xmlns:d=\"http://schemas.xmlsoap.org/ws/2005/04/discovery\""
               " xmlns:dn=\"http://www.onvif.org/ver10/network/wsdl\">"
               "<e:Header>"
               "<w:MessageID>uuid:%1</w:MessageID>"
               "<w:To e:mustUnderstand=\"true\">"
               "urn:schemas-xmlsoap-org:ws:2005:04:discovery</w:To>"
               "<w:Action e:mustUnderstand=\"true\">"
               "http://schemas.xmlsoap.org/ws/2005/04/discovery/Probe"
               "</w:Action>"
               "</e:Header>"
               "<e:Body><d:Probe><d:Types>dn:NetworkVideoTransmitter</d:Types>"
               "</d:Probe></e:Body>"
               "</e:Envelope>")
        .arg(uuid)
        .toUtf8();
}

QVector<OnvifDevice> OnvifDiscovery::parseProbeMatch(const QByteArray& xml)
{
    QVector<OnvifDevice> out;
    QXmlStreamReader reader(xml);
    QString xaddrs;
    QString scopes;
    QString types;

    // One ProbeMatch = one camera. Namespaces are matched by LOCAL name:
    // the prefix and namespace versions differ between camera vendors.
    auto flush = [&] {
        const QStringList urls =
            xaddrs.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (!urls.isEmpty()) {
            OnvifDevice dev;
            dev.endpoint = urls.first();
            dev.address = QUrl(dev.endpoint).host();
            dev.types = types.simplified();
            dev.name = nameFromScopes(scopes);
            if (dev.name.isEmpty())
                dev.name = dev.address;
            out.append(dev);
        }
        xaddrs.clear();
        scopes.clear();
        types.clear();
    };

    while (!reader.atEnd()) {
        const QXmlStreamReader::TokenType token = reader.readNext();
        if (token == QXmlStreamReader::StartElement) {
            const QString local = reader.name().toString();
            if (local == QLatin1String("XAddrs"))
                xaddrs = reader.readElementText();
            else if (local == QLatin1String("Scopes"))
                scopes = reader.readElementText();
            else if (local == QLatin1String("Types"))
                types = reader.readElementText();
        } else if (token == QXmlStreamReader::EndElement &&
                   reader.name() == QLatin1String("ProbeMatch")) {
            flush();
        }
    }
    if (reader.hasError()) {
        // Malformed datagram (garbage on the multicast group): drop it
        // whole rather than report a half-parsed camera.
        return {};
    }
    flush();   // tolerate a datagram that omits the closing tag
    return out;
}

QVector<OnvifDevice> OnvifDiscovery::discover(int timeoutMs, QString* error)
{
    QVector<OnvifDevice> found;
    if (error != nullptr)
        error->clear();

    QUdpSocket socket;
    // Ephemeral source port: cameras answer the Probe with a UNICAST
    // ProbeMatches to it (they do not broadcast the answer).
    if (!socket.bind(QHostAddress(QHostAddress::AnyIPv4), 0,
                     QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint)) {
        if (error != nullptr)
            *error = QStringLiteral("WS-Discovery: cannot bind UDP: %1")
                         .arg(socket.errorString());
        return found;
    }
    socket.setSocketOption(QAbstractSocket::MulticastTtlOption, 2);

    const QByteArray probe = probeMessage();
    QElapsedTimer clock;
    clock.start();
    qint64 nextSend = 0;
    // The probe is multicast three times: one UDP datagram is lossy and
    // sleepy cameras drop the first one.
    while (clock.elapsed() < timeoutMs) {
        if (clock.elapsed() >= nextSend) {
            socket.writeDatagram(probe, QHostAddress(QStringLiteral(
                                             "239.255.255.250")),
                                 kDiscoveryPort);
            nextSend = clock.elapsed() + qMax(1, timeoutMs / 3);
        }
        if (!socket.waitForReadyRead(100))
            continue;
        while (socket.hasPendingDatagrams()) {
            QByteArray datagram;
            datagram.resize(int(socket.pendingDatagramSize()));
            socket.readDatagram(datagram.data(), datagram.size());
            const QVector<OnvifDevice> matches = parseProbeMatch(datagram);
            for (const OnvifDevice& dev : matches) {
                bool duplicate = false;
                for (const OnvifDevice& have : found)
                    duplicate = duplicate || have.endpoint == dev.endpoint;
                if (!duplicate)
                    found.append(dev);
            }
        }
    }
    return found;
}

} // namespace evision
