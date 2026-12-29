#include "input/OnvifStreamUri.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QEventLoop>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRandomGenerator>
#include <QUrl>
#include <QXmlStreamReader>

namespace evision {

namespace {
constexpr const char* kMediaNs = "http://www.onvif.org/ver10/media/wsdl";
constexpr const char* kSoapNs = "http://www.w3.org/2003/05/soap-envelope";
constexpr const char* kSecExtNs =
    "http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-"
    "wssecurity-secext-1.0.xsd";
constexpr const char* kWsuNs =
    "http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-"
    "wssecurity-utility-1.0.xsd";
constexpr const char* kPasswordDigestType =
    "http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-"
    "username-token-profile-1.0#PasswordDigest";
constexpr const char* kBase64Type =
    "http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-"
    "soap-message-security-1.0#Base64Binary";
} // namespace

QByteArray OnvifStreamUri::getProfilesBody()
{
    return QStringLiteral(
               "<tds:GetProfiles xmlns:tds=\"%1\"/>")
        .arg(QLatin1String(kMediaNs))
        .toUtf8();
}

QByteArray OnvifStreamUri::getStreamUriBody(const QString& profileToken)
{
    // RTP-Unicast / RTSP — the only transport the player understands.
    return QStringLiteral(
               "<tds:GetStreamUri xmlns:tds=\"%1\">"
               "<tds:StreamSetup>"
               "<tt:Stream xmlns:tt=\"http://www.onvif.org/ver10/schema\">RTP-Unicast</tt:Stream>"
               "<tt:Transport xmlns:tt=\"http://www.onvif.org/ver10/schema\">"
               "<tt:Protocol>RTSP</tt:Protocol></tt:Transport>"
               "</tds:StreamSetup>"
               "<tds:ProfileToken>%2</tds:ProfileToken>"
               "</tds:GetStreamUri>")
        .arg(QLatin1String(kMediaNs), profileToken.toHtmlEscaped())
        .toUtf8();
}

QByteArray OnvifStreamUri::securityHeader(const QString& user,
                                          const QString& password,
                                          const QByteArray& nonce,
                                          const QString& created)
{
    if (user.isEmpty())
        return QByteArray();
    // PasswordDigest = Base64(SHA1(nonce_raw + created + password)).
    QCryptographicHash sha1(QCryptographicHash::Sha1);
    sha1.addData(nonce);
    sha1.addData(created.toUtf8());
    sha1.addData(password.toUtf8());
    const QByteArray digest = sha1.result().toBase64();
    return QStringLiteral(
               "<wsse:Security xmlns:wsse=\"%1\" xmlns:wsu=\"%2\" "
               "xmlns:soap=\"%3\" soap:mustUnderstand=\"true\">"
               "<wsse:UsernameToken>"
               "<wsse:Username>%4</wsse:Username>"
               "<wsse:Password Type=\"%5\">%6</wsse:Password>"
               "<wsse:Nonce EncodingType=\"%7\">%8</wsse:Nonce>"
               "<wsu:Created>%9</wsu:Created>"
               "</wsse:UsernameToken></wsse:Security>")
        .arg(QLatin1String(kSecExtNs), QLatin1String(kWsuNs),
             QLatin1String(kSoapNs), user.toHtmlEscaped(),
             QLatin1String(kPasswordDigestType), QString::fromLatin1(digest),
             QLatin1String(kBase64Type), QString::fromLatin1(nonce.toBase64()),
             created)
        .toUtf8();
}

QByteArray OnvifStreamUri::envelope(const QByteArray& body,
                                    const QByteArray& security)
{
    return QStringLiteral(
               "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
               "<s:Envelope xmlns:s=\"%1\">"
               "<s:Header>%2</s:Header><s:Body>%3</s:Body></s:Envelope>")
        .arg(QLatin1String(kSoapNs), QString::fromUtf8(security),
             QString::fromUtf8(body))
        .toUtf8();
}

QString OnvifStreamUri::firstProfileToken(const QByteArray& xml)
{
    // Namespaces vary between vendors: match by LOCAL name only.
    QXmlStreamReader r(xml);
    QString lastToken;
    while (!r.atEnd()) {
        r.readNext();
        if (!r.isStartElement())
            continue;
        if (r.name() == QLatin1String("Profiles")) {
            const QString token =
                r.attributes().value(QStringLiteral("token")).toString();
            if (!token.isEmpty())
                return token;
            lastToken = token;
        }
    }
    return lastToken;
}

QString OnvifStreamUri::streamUriFromXml(const QByteArray& xml)
{
    QXmlStreamReader r(xml);
    while (!r.atEnd()) {
        r.readNext();
        if (r.isStartElement() && r.name() == QLatin1String("Uri")) {
            const QString uri = r.readElementText().trimmed();
            if (!uri.isEmpty())
                return uri;
        }
    }
    return QString();
}

QByteArray OnvifStreamUri::post(const QString& url, const QByteArray& payload,
                                bool insecure, int timeoutMs,
                                QByteArray* reply, QString* error,
                                const QByteArray& authorization,
                                int* httpStatus)
{
    QNetworkAccessManager nam;
    QNetworkRequest req{QUrl(url)};
    req.setHeader(QNetworkRequest::ContentTypeHeader,
                  QStringLiteral("application/soap+xml; charset=utf-8"));
    // HTTP Basic fallback (see the header comment): set only on the
    // retry, so a token-capable camera never sees the plain password.
    if (!authorization.isEmpty())
        req.setRawHeader("Authorization", authorization);
    req.setTransferTimeout(timeoutMs > 0 ? timeoutMs : 6000);
    QNetworkReply* r = nam.post(req, payload);
    if (insecure) {
        // Self-signed camera certificates: accepted only when the user
        // ticked "Accept self-signed" for this camera.
        r->ignoreSslErrors();
    }
    QEventLoop loop;
    QObject::connect(r, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    loop.exec();
    *reply = r->readAll();
    if (httpStatus != nullptr) {
        *httpStatus = r->attribute(
                          QNetworkRequest::HttpStatusCodeAttribute)
                          .toInt();
    }
    const QNetworkReply::NetworkError code = r->error();
    const QString text = r->errorString();
    r->deleteLater();
    if (code != QNetworkReply::NoError) {
        if (error != nullptr)
            *error = text.isEmpty() ? QStringLiteral("network error") : text;
        return QByteArray();
    }
    return *reply;
}

bool OnvifStreamUri::streamUri(const OnvifDevice& device, const QString& user,
                               const QString& password, bool insecure,
                               int timeoutMs, QString* uri, QString* error)
{
    if (device.endpoint.isEmpty()) {
        if (error != nullptr)
            *error = QStringLiteral("No ONVIF endpoint.");
        return false;
    }
    // One nonce/created pair per call (replays are rejected by cameras).
    QByteArray nonce(16, Qt::Uninitialized);
    for (int i = 0; i < nonce.size(); ++i)
        nonce[i] = char(QRandomGenerator::global()->bounded(256));
    const QString created =
        QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    const QByteArray sec = securityHeader(user, password, nonce, created);
    // HTTP Basic is the fallback login some firmwares accept INSTEAD of
    // the WS-Security token (e.g. Android cameras on :8000 answer
    // Basic and 401 the token). It is sent only after a 401 — a
    // token-capable camera never sees the plain password.
    QByteArray basicAuth;
    if (!user.isEmpty()) {
        basicAuth = QByteArrayLiteral("Basic ")
                    + (user + QLatin1Char(':') + password).toUtf8().toBase64();
    }

    bool useBasic = false;
    // One SOAP call: WS-Security first, then ONE Basic retry on 401.
    // The mode that worked is remembered, so GetStreamUri skips the
    // doomed token attempt.
    auto send = [&](const QByteArray& body, QString* netError) {
        int status = 0;
        QByteArray out;
        if (!useBasic) {
            out = post(device.endpoint, envelope(body, sec), insecure,
                       timeoutMs, &out, netError, QByteArray(), &status);
            if (!out.isEmpty() || status != 401 || basicAuth.isEmpty())
                return out;
        }
        out = post(device.endpoint, envelope(body, QByteArray()), insecure,
                   timeoutMs, &out, netError, basicAuth, &status);
        if (!out.isEmpty())
            useBasic = true;
        return out;
    };

    QString netError;
    QByteArray reply = send(getProfilesBody(), &netError);
    if (reply.isEmpty()) {
        if (error != nullptr)
            *error = QStringLiteral("GetProfiles failed: %1").arg(netError);
        return false;
    }
    const QString token = firstProfileToken(reply);
    if (token.isEmpty()) {
        if (error != nullptr)
            *error = QStringLiteral("No media profile in the reply.");
        return false;
    }
    reply = send(getStreamUriBody(token), &netError);
    if (reply.isEmpty()) {
        if (error != nullptr)
            *error = QStringLiteral("GetStreamUri failed: %1").arg(netError);
        return false;
    }
    const QString found = streamUriFromXml(reply);
    if (found.isEmpty()) {
        if (error != nullptr)
            *error = QStringLiteral("No stream URI in the reply.");
        return false;
    }
    if (uri != nullptr)
        *uri = found;
    return true;
}

} // namespace evision
