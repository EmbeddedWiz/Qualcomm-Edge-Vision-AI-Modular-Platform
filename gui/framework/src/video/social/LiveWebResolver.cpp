#include "LiveWebResolver.h"

#include "UrlTools.h"

#include <QEventLoop>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QTimer>
#include <QUrl>

namespace evision::social {
namespace {

// ---------------------------------------------------------------- constants
// The single drifting identity. Symptom when it ages out:
// playabilityStatus=LOGIN_REQUIRED "confirm you are not a bot".
constexpr const char* kClientVersion = "1.65.10";
constexpr const char* kVrUa =
    "com.google.android.apps.youtube.vr.oculus/1.65.10 (Linux; U; Android 14; "
    "UP1A.231005.007.A1) gzip";
constexpr const char* kBrowserUa =
    "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) "
    "Chrome/131.0.0.0 Safari/537.36";
constexpr const char* kFallbackApiKey =
    "AIzaSyAO_FJ2SlqU8Q4STEHLGCilw_Y9_11qcW8";
constexpr int kRequestTimeoutMs = 30000;
constexpr int kPollIntervalMs = 100;

struct HttpResult {
    int status = 0;
    QByteArray body;
    QString error;
    bool canceled = false;
};

using HeaderList = QVector<QPair<QByteArray, QByteArray>>;

HttpResult httpRequest(QNetworkAccessManager& nam, const QUrl& url,
                       const QByteArray& userAgent, const HeaderList& headers,
                       const QByteArray& postBody, std::atomic<bool>* cancel,
                       const std::function<void()>& tick)
{
    HttpResult out;
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader, QString::fromLatin1(userAgent));
    req.setTransferTimeout(kRequestTimeoutMs);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                     QNetworkRequest::NoLessSafeRedirectPolicy);
    for (const auto& h : headers)
        req.setRawHeader(h.first, h.second);

    QNetworkReply* reply = postBody.isNull() ? nam.get(req)
                                             : nam.post(req, postBody);
    QEventLoop loop;
    QTimer poll;
    poll.setInterval(kPollIntervalMs);
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
        if (tick)
            tick();
        if (cancel && cancel->load() && reply->isRunning()) {
            out.canceled = true;
            reply->abort();
        }
    });
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    poll.start();
    loop.exec();
    poll.stop();

    out.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    // A transfer timeout or cancel closes the reply device; readAll() on it
    // spams "QIODevice::read: device not open" and yields nothing.
    if (reply->isOpen())
        out.body = reply->readAll();
    if (out.canceled || (cancel && cancel->load())) {
        out.canceled = true;
        out.error = QStringLiteral("cancelled");
    } else if (reply->error() != QNetworkReply::NoError && out.status == 0) {
        out.error = reply->errorString();
    } else if (reply->error() != QNetworkReply::NoError && out.body.isEmpty()
               && out.status >= 400) {
        out.error = reply->errorString();
    }
    delete reply;
    return out;
}

QString decodeJsString(QString s)
{
    s.replace(QLatin1String("\\/"), QLatin1String("/"));
    s.replace(QLatin1String("\\\""), QLatin1String("\""));
    s.replace(QLatin1String("\\\\"), QLatin1String("\\"));
    return QUrl::fromPercentEncoding(s.toUtf8());
}

QString baseDir(const QString& base)
{
    const int q = base.indexOf(QRegularExpression(QStringLiteral("[?#]")));
    const QString b = q < 0 ? base : base.left(q);
    const int scheme = b.indexOf(QLatin1String("://"));
    const int slash = b.lastIndexOf(QLatin1Char('/'));
    if (scheme >= 0 && slash > scheme + 2)
        return b.left(slash + 1);
    return b + QLatin1Char('/');
}

QString resolveUrl(const QString& base, const QString& ref)
{
    if (ref.startsWith(QLatin1String("http://"))
        || ref.startsWith(QLatin1String("https://")))
        return ref;
    if (base.isEmpty())
        return ref;
    if (ref.startsWith(QLatin1Char('/'))) {
        const int scheme = base.indexOf(QLatin1String("://"));
        int hostEnd = base.indexOf(QLatin1Char('/'), scheme < 0 ? 0 : scheme + 3);
        if (hostEnd < 0)
            hostEnd = base.size();
        return base.left(hostEnd) + ref;
    }
    return baseDir(base) + ref;
}

} // namespace

namespace detail {

bool extractWatchPageFields(const QString& html, WatchPageFields& out)
{
    out = WatchPageFields{};

    static const QRegularExpression visitor(
        QStringLiteral("\"visitorData\"\\s*:\\s*\"([^\"]+)\""));
    const auto vm = visitor.match(html);
    if (vm.hasMatch())
        out.visitorData = decodeJsString(vm.captured(1));

    static const QRegularExpression keyJson(
        QStringLiteral("\"INNERTUBE_API_KEY\"\\s*:\\s*\"([^\"]+)\""));
    static const QRegularExpression keyAssign(
        QStringLiteral("INNERTUBE_API_KEY\\s*=\\s*[\"']([^\"']+)[\"']"));
    static const QRegularExpression keyBare(
        QStringLiteral("INNERTUBE_API_KEY\\s*:\\s*\"([^\"]+)\""));
    const auto km = keyJson.match(html);
    if (km.hasMatch())
        out.apiKey = km.captured(1);
    if (out.apiKey.isEmpty()) {
        const auto ka = keyAssign.match(html);
        if (ka.hasMatch())
            out.apiKey = ka.captured(1);
    }
    if (out.apiKey.isEmpty()) {
        const auto kb = keyBare.match(html);
        if (kb.hasMatch())
            out.apiKey = kb.captured(1);
    }
    if (out.apiKey.isEmpty())
        out.apiKey = QString::fromLatin1(kFallbackApiKey);

    return !out.visitorData.isEmpty();
}

bool parsePlayerResponse(const QByteArray& json, PlayerInfo& out, QString& error)
{
    out = PlayerInfo{};
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        error = QStringLiteral("player response is not JSON: %1")
                    .arg(pe.errorString());
        return false;
    }
    const QJsonObject root = doc.object();
    const QJsonObject playability = root.value(QStringLiteral("playabilityStatus"))
                                        .toObject();
    out.status = playability.value(QStringLiteral("status")).toString();
    out.reason = playability.value(QStringLiteral("reason")).toString();
    const QJsonObject video = root.value(QStringLiteral("videoDetails")).toObject();
    out.videoId = video.value(QStringLiteral("videoId")).toString();
    out.title = video.value(QStringLiteral("title")).toString();
    // isLiveContent stays true for finished broadcasts; only isLive means
    // an active feed.
    out.isLive = video.value(QStringLiteral("isLive")).toBool(false);
    const QJsonObject streaming = root.value(QStringLiteral("streamingData")).toObject();
    out.hlsManifestUrl = streaming.value(QStringLiteral("hlsManifestUrl")).toString();
    return true;
}

QVector<HlsVariant> parseMasterPlaylist(const QString& text, const QString& baseUrl)
{
    QVector<HlsVariant> out;
    const QStringList lines = text.split(QLatin1Char('\n'));
    static const QRegularExpression resolution(
        QStringLiteral("RESOLUTION=(\\d+)x(\\d+)"));
    static const QRegularExpression codecs(
        QStringLiteral("CODECS=\"([^\"]*)\""));

    for (int i = 0; i < lines.size(); ++i) {
        const QString line = lines.at(i).trimmed();
        if (!line.startsWith(QLatin1String("#EXT-X-STREAM-INF:")))
            continue;

        HlsVariant v;
        const auto rm = resolution.match(line);
        if (rm.hasMatch()) {
            v.width = rm.captured(1).toInt();
            v.height = rm.captured(2).toInt();
        }
        const auto cm = codecs.match(line);
        if (cm.hasMatch())
            v.codecs = cm.captured(1);

        for (int j = i + 1; j < lines.size(); ++j) {
            const QString next = lines.at(j).trimmed();
            if (next.isEmpty() || next.startsWith(QLatin1Char('#')))
                continue;
            v.url = resolveUrl(baseUrl, next);
            break;
        }
        if (!v.url.isEmpty())
            out.push_back(v);
    }
    return out;
}

int pickVariantIndex(const QVector<HlsVariant>& variants, int maxHeight)
{
    if (variants.isEmpty())
        return -1;

    auto isAvc = [](const HlsVariant& v) {
        return v.codecs.contains(QLatin1String("avc1"), Qt::CaseInsensitive);
    };

    // Resolution preference: 720p, then 480p, then 360p.
    for (const int want : {720, 480, 360}) {
        if (want > maxHeight)
            continue;
        int best = -1;
        for (int i = 0; i < variants.size(); ++i) {
            if (!isAvc(variants.at(i)) || variants.at(i).height != want)
                continue;
            if (best < 0 || variants.at(i).width > variants.at(best).width)
                best = i;
        }
        if (best >= 0)
            return best;
    }

    // Highest avc1 that fits the cap.
    int best = -1;
    for (int i = 0; i < variants.size(); ++i) {
        const HlsVariant& v = variants.at(i);
        if (!isAvc(v) || v.height <= 0 || v.height > maxHeight)
            continue;
        if (best < 0 || v.height > variants.at(best).height
            || (v.height == variants.at(best).height
                && v.width > variants.at(best).width))
            best = i;
    }
    if (best >= 0)
        return best;

    // Lowest avc1 if everything is above the cap.
    for (int i = 0; i < variants.size(); ++i) {
        const HlsVariant& v = variants.at(i);
        if (!isAvc(v) || v.height <= 0)
            continue;
        if (best < 0 || v.height < variants.at(best).height)
            best = i;
    }
    if (best >= 0)
        return best;

    // No avc1 at all: highest that fits, else the first entry.
    for (int i = 0; i < variants.size(); ++i) {
        const HlsVariant& v = variants.at(i);
        if (v.height > 0 && v.height <= maxHeight
            && (best < 0 || v.height > variants.at(best).height))
            best = i;
    }
    return best >= 0 ? best : 0;
}

} // namespace detail

ResolveResult LiveWebResolver::resolve(const QString& url,
                                       std::atomic<bool>* cancel,
                                       const std::function<void()>& tick,
                                       int maxHeight) const
{
    ResolveResult result;
    const QString id = videoId(url);
    if (id.isEmpty()) {
        result.fatal = true;
        result.error = QStringLiteral("cannot extract a YouTube video id");
        return result;
    }

    QNetworkAccessManager nam;

    const QUrl watch(QStringLiteral("https://www.youtube.com/watch?v=%1&hl=en&gl=US&has_verified=1")
                         .arg(id));
    const HttpResult page = httpRequest(
        nam, watch, QByteArray(kBrowserUa),
        {{QByteArrayLiteral("Accept-Language"), QByteArrayLiteral("en-US,en;q=0.9")}},
        QByteArray(), cancel, tick);
    if (page.canceled) {
        result.error = QStringLiteral("cancelled");
        return result;
    }
    if (page.status != 200) {
        result.error = page.status > 0
            ? QStringLiteral("watch page HTTP %1").arg(page.status)
            : QStringLiteral("watch page: %1").arg(page.error);
        return result;
    }

    detail::WatchPageFields fields;
    if (!detail::extractWatchPageFields(QString::fromUtf8(page.body), fields)) {
        result.error = QStringLiteral(
            "visitorData not found (consent/interstitial page?)");
        return result;
    }

    QJsonObject client;
    client[QStringLiteral("clientName")] = QStringLiteral("ANDROID_VR");
    client[QStringLiteral("clientVersion")] = QString::fromLatin1(kClientVersion);
    client[QStringLiteral("deviceMake")] = QStringLiteral("Oculus");
    client[QStringLiteral("deviceModel")] = QStringLiteral("Quest 3");
    client[QStringLiteral("osName")] = QStringLiteral("Android");
    client[QStringLiteral("osVersion")] = QStringLiteral("14");
    client[QStringLiteral("androidSdkVersion")] = 32;
    client[QStringLiteral("hl")] = QStringLiteral("en");
    client[QStringLiteral("gl")] = QStringLiteral("US");
    client[QStringLiteral("userAgent")] = QString::fromLatin1(kVrUa);
    client[QStringLiteral("visitorData")] = fields.visitorData;

    QJsonObject thirdParty;
    thirdParty[QStringLiteral("embedUrl")] = QStringLiteral("https://www.youtube.com/");
    QJsonObject context;
    context[QStringLiteral("client")] = client;
    context[QStringLiteral("thirdParty")] = thirdParty;
    QJsonObject request;
    request[QStringLiteral("context")] = context;
    request[QStringLiteral("videoId")] = id;
    const QByteArray body =
        QJsonDocument(request).toJson(QJsonDocument::Compact);

    const HeaderList headers = {
        {QByteArrayLiteral("Content-Type"), QByteArrayLiteral("application/json")},
        {QByteArrayLiteral("X-Goog-Api-Format-Version"), QByteArrayLiteral("2")},
        {QByteArrayLiteral("X-YouTube-Client-Name"), QByteArrayLiteral("28")},
        {QByteArrayLiteral("X-YouTube-Client-Version"),
         QByteArray(kClientVersion)},
        {QByteArrayLiteral("X-Goog-Visitor-Id"),
         fields.visitorData.toUtf8()},
    };
    const QUrl playerUrl(
        QStringLiteral("https://www.youtube.com/youtubei/v1/player?key=%1&prettyPrint=false")
            .arg(fields.apiKey));
    const HttpResult player = httpRequest(
        nam, playerUrl, QByteArray(kVrUa), headers, body, cancel, tick);
    if (player.canceled) {
        result.error = QStringLiteral("cancelled");
        return result;
    }
    if (player.status != 200) {
        result.error = player.status > 0
            ? QStringLiteral("player api HTTP %1").arg(player.status)
            : QStringLiteral("player api: %1").arg(player.error);
        return result;
    }

    detail::PlayerInfo info;
    QString parseError;
    if (!detail::parsePlayerResponse(player.body, info, parseError)) {
        result.error = parseError;
        return result;
    }

    result.stream.videoId = info.videoId.isEmpty() ? id : info.videoId;
    result.stream.title = info.title;
    result.stream.playability = info.status;
    result.stream.isLive = info.isLive;

    if (info.status != QLatin1String("OK")) {
        result.fatal = true;
        result.error = QStringLiteral("playabilityStatus=%1")
                           .arg(info.status.isEmpty() ? QStringLiteral("?")
                                                      : info.status);
        if (!info.reason.isEmpty())
            result.error += QStringLiteral(" (%1)").arg(info.reason);
        if (info.status == QLatin1String("LOGIN_REQUIRED"))
            result.error += QStringLiteral(
                " — the ANDROID_VR client identity aged out "
                "(bump kClientVersion/kVrUa)");
        return result;
    }
    if (!info.isLive) {
        result.fatal = true;
        result.error = QStringLiteral("not a live stream (VOD given)");
        return result;
    }
    if (info.hlsManifestUrl.isEmpty()) {
        result.fatal = true;
        result.error = QStringLiteral("no streamingData.hlsManifestUrl");
        return result;
    }
    result.stream.masterUrl = info.hlsManifestUrl;

    const HttpResult master = httpRequest(
        nam, QUrl(info.hlsManifestUrl), QByteArray(kBrowserUa), {},
        QByteArray(), cancel, tick);
    if (master.canceled) {
        result.error = QStringLiteral("cancelled");
        return result;
    }
    if (master.status != 200) {
        result.error = master.status > 0
            ? QStringLiteral("master playlist HTTP %1 (re-resolve)").arg(master.status)
            : QStringLiteral("master playlist: %1").arg(master.error);
        return result;
    }

    const QVector<detail::HlsVariant> variants = detail::parseMasterPlaylist(
        QString::fromUtf8(master.body), info.hlsManifestUrl);
    const int chosen = detail::pickVariantIndex(variants, maxHeight);
    if (chosen < 0) {
        result.error = QStringLiteral("master playlist: no variants parsed");
        return result;
    }
    result.stream.variantUrl = variants.at(chosen).url;
    result.stream.width = variants.at(chosen).width;
    result.stream.height = variants.at(chosen).height;
    result.ok = true;
    return result;
}

} // namespace evision::social
