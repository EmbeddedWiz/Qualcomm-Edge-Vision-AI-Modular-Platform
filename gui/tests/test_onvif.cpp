#include <QCryptographicHash>
#include <QtTest>

#include "input/OnvifDiscovery.h"
#include "input/OnvifStreamUri.h"

// ------------------------------------------------------------------ #
// WS-Discovery wire format without hardware: the ProbeMatches parser
// and the Probe envelope. The live multicast probe (discover()) needs a
// camera on the LAN and is exercised in the VM demo run instead.
// ------------------------------------------------------------------ #
using namespace evision;

class TestOnvif : public QObject {
    Q_OBJECT
private slots:
    void parsesProbeMatch();
    void parsesSeveralMatchesInOneDatagram();
    void ignoresDatagramWithoutXAddrs();
    void rejectsMalformedXml();
    void probeCarriesUniqueMessageId();

    // OnvifStreamUri: the GetStreamUri seam (vendor prefixes vary).
    void firstProfileTokenParses();
    void streamUriParses();
    void securityHeaderCarriesDigest();
    void streamUriBodiesCarryProfile();
};

namespace {
// A real-shape ONVIF ProbeMatches reply (prefixes vary between vendors,
// so the parser must match by local name).
const char* kReply = R"(<?xml version="1.0" encoding="UTF-8"?>
<SOAP-ENV:Envelope xmlns:SOAP-ENV="http://www.w3.org/2003/05/soap-envelope"
 xmlns:dn="http://www.onvif.org/ver10/network/wsdl"
 xmlns:wsdd="http://schemas.xmlsoap.org/ws/2005/04/discovery"
 xmlns:wsa="http://schemas.xmlsoap.org/ws/2004/08/addressing">
 <SOAP-ENV:Header/>
 <SOAP-ENV:Body>
  <wsdd:ProbeMatches>
   <wsdd:ProbeMatch>
    <wsa:EndpointReference><wsa:Address>urn:uuid:8f4e6a7c-1b2d-4c3e-9f10-2a3b4c5d6e7f</wsa:Address></wsa:EndpointReference>
    <wsdd:Types>dn:NetworkVideoTransmitter tds:Device</wsdd:Types>
    <wsdd:Scopes>onvif://www.onvif.org/type/video_encoder onvif://www.onvif.org/name/Front%20Door onvif://www.onvif.org/hardware/IPC-2000 onvif://www.onvif.org/location/country/ru</wsdd:Scopes>
    <wsdd:XAddrs>http://192.168.1.64/onvif/device_service</wsdd:XAddrs>
    <wsdd:MetadataVersion>1</wsdd:MetadataVersion>
   </wsdd:ProbeMatch>
  </wsdd:ProbeMatches>
 </SOAP-ENV:Body>
</SOAP-ENV:Envelope>)";
} // namespace

void TestOnvif::parsesProbeMatch()
{
    const QVector<OnvifDevice> found = OnvifDiscovery::parseProbeMatch(kReply);
    QCOMPARE(found.size(), 1);
    QCOMPARE(found.first().name, QStringLiteral("Front Door"));
    QCOMPARE(found.first().address, QStringLiteral("192.168.1.64"));
    QCOMPARE(found.first().endpoint,
             QStringLiteral("http://192.168.1.64/onvif/device_service"));
}

void TestOnvif::parsesSeveralMatchesInOneDatagram()
{
    // Vendors that batch: two ProbeMatch elements, different XAddrs.
    const QByteArray xml = R"(<?xml version="1.0" encoding="UTF-8"?>
<e:Envelope xmlns:e="http://www.w3.org/2003/05/soap-envelope"
 xmlns:d="http://schemas.xmlsoap.org/ws/2005/04/discovery">
 <e:Body><d:ProbeMatches>
  <d:ProbeMatch>
   <d:Scopes>onvif://www.onvif.org/name/Cam%20A</d:Scopes>
   <d:XAddrs>http://192.168.1.64/onvif/device_service</d:XAddrs>
  </d:ProbeMatch>
  <d:ProbeMatch>
   <d:XAddrs>http://10.0.0.7/onvif/device_service</d:XAddrs>
  </d:ProbeMatch>
 </d:ProbeMatches></e:Body>
</e:Envelope>)";
    const QVector<OnvifDevice> found = OnvifDiscovery::parseProbeMatch(xml);
    QCOMPARE(found.size(), 2);
    QCOMPARE(found.at(0).name, QStringLiteral("Cam A"));
    QCOMPARE(found.at(0).address, QStringLiteral("192.168.1.64"));
    // No scopes: the host doubles as the name (never an empty row).
    QCOMPARE(found.at(1).name, QStringLiteral("10.0.0.7"));
    QCOMPARE(found.at(1).address, QStringLiteral("10.0.0.7"));
}

void TestOnvif::ignoresDatagramWithoutXAddrs()
{
    // A Hello/Bye or an unrelated SOAP message: no XAddrs, no camera.
    const QByteArray hello =
        "<?xml version=\"1.0\"?><e:Envelope xmlns:e=\"http://www.w3.org/"
        "2003/05/soap-envelope\"><e:Body><d:Hello><d:Types>dn:X</d:Types>"
        "</d:Hello></e:Body></e:Envelope>";
    QVERIFY(OnvifDiscovery::parseProbeMatch(hello).isEmpty());
}

void TestOnvif::rejectsMalformedXml()
{
    QVERIFY(OnvifDiscovery::parseProbeMatch("<<<not xml>>>").isEmpty());
    QVERIFY(OnvifDiscovery::parseProbeMatch(QByteArray()).isEmpty());
}

void TestOnvif::probeCarriesUniqueMessageId()
{
    const QByteArray a = OnvifDiscovery::probeMessage();
    const QByteArray b = OnvifDiscovery::probeMessage();
    QVERIFY(a.contains("NetworkVideoTransmitter"));
    QVERIFY(a.contains("MessageID"));
    QVERIFY(a != b);   // fresh uuid per probe
}

void TestOnvif::firstProfileTokenParses()
{
    // trt prefix on one camera, tptz on another — local-name matching.
    const QByteArray xml = R"(<?xml version="1.0"?>
<s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope">
 <s:Body><trt:GetProfilesResponse
  xmlns:trt="http://www.onvif.org/ver10/media/wsdl">
  <trt:Profiles token="Profile_1" fixed="true">
   <tt:Name xmlns:tt="http://www.onvif.org/ver10/schema">mainStream</tt:Name>
  </trt:Profiles>
  <trt:Profiles token="Profile_2"/>
 </trt:GetProfilesResponse></s:Body>
</s:Envelope>)";
    QCOMPARE(OnvifStreamUri::firstProfileToken(xml), QStringLiteral("Profile_1"));
    QVERIFY(OnvifStreamUri::firstProfileToken(QByteArray("<x/>")).isEmpty());
}

void TestOnvif::streamUriParses()
{
    const QByteArray xml = R"(<?xml version="1.0"?>
<s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope">
 <s:Body><trt:GetStreamUriResponse
  xmlns:trt="http://www.onvif.org/ver10/media/wsdl">
  <trt:MediaUri>
   <tt:Uri xmlns:tt="http://www.onvif.org/ver10/schema">rtsp://192.168.1.64:554/Streaming/Channels/101?transportmode=unicast</tt:Uri>
  </trt:MediaUri>
 </trt:GetStreamUriResponse></s:Body>
</s:Envelope>)";
    QCOMPARE(OnvifStreamUri::streamUriFromXml(xml),
             QStringLiteral("rtsp://192.168.1.64:554/Streaming/"
                            "Channels/101?transportmode=unicast"));
    QVERIFY(OnvifStreamUri::streamUriFromXml(QByteArray("<x/>")).isEmpty());
}

void TestOnvif::securityHeaderCarriesDigest()
{
    const QByteArray nonce("0123456789abcdef", 16);
    const QString created = QStringLiteral("2026-11-27T10:00:00Z");
    const QByteArray header = OnvifStreamUri::securityHeader(
        QStringLiteral("admin"), QStringLiteral("secret"), nonce, created);
    // PasswordDigest = Base64(SHA1(nonce_raw + created + password)).
    QCryptographicHash sha1(QCryptographicHash::Sha1);
    sha1.addData(nonce);
    sha1.addData(created.toUtf8());
    sha1.addData(QByteArray("secret"));
    const QByteArray digest = sha1.result().toBase64();
    QVERIFY(header.contains("<wsse:Username>admin</wsse:Username>"));
    QVERIFY(header.contains(digest));
    QVERIFY(header.contains(nonce.toBase64()));
    QVERIFY(header.contains(created.toUtf8()));
    // Anonymous calls carry no header at all.
    QVERIFY(OnvifStreamUri::securityHeader(QString(), QString(), nonce,
                                           created).isEmpty());
}

void TestOnvif::streamUriBodiesCarryProfile()
{
    const QByteArray profiles = OnvifStreamUri::getProfilesBody();
    QVERIFY(profiles.contains("GetProfiles"));
    QVERIFY(profiles.contains("ver10/media/wsdl"));
    const QByteArray uri =
        OnvifStreamUri::getStreamUriBody(QStringLiteral("Profile_1"));
    QVERIFY(uri.contains("GetStreamUri"));
    QVERIFY(uri.contains("Profile_1"));
    QVERIFY(uri.contains("RTP-Unicast"));
    QVERIFY(uri.contains("RTSP"));
    // The envelope wraps body + optional security header.
    const QByteArray nonce("0123456789abcdef", 16);
    const QByteArray env = OnvifStreamUri::envelope(
        uri, OnvifStreamUri::securityHeader(QStringLiteral("u"),
                                            QStringLiteral("p"), nonce,
                                            QStringLiteral("2026-11-27T10:00:00Z")));
    QVERIFY(env.contains("Envelope"));
    QVERIFY(env.contains("Security"));
    QVERIFY(env.contains("GetStreamUri"));
}

QTEST_MAIN(TestOnvif)
#include "test_onvif.moc"
